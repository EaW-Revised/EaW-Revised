// Decoding queued unit types side by side. Each type is decoded into rows of its own; the load then commits them in queue
// order, so every row, index, note and queue entry is the one decoding them one after the other gives.

#include "unit_tables_decode.hpp"

#include "eawr/core/load_profile.hpp"

#include <algorithm>
#include <condition_variable>
#include <thread>

namespace eawr::units::unit_tables_detail {
namespace {
// A batch below this is not worth waking the helpers for (the pinned fleet, a chain of single follow-ups).
constexpr std::size_t least_batch = 32;
// Rows held between decode and commit stay bounded.
constexpr std::size_t most_batch = 512;
constexpr unsigned most_threads = 16;
} // namespace

FrameCache::Slot* FrameCache::find(const std::string& path) const {
    const std::lock_guard lock(mutex_);
    const auto found = slots_.find(path);
    return found == slots_.end() ? nullptr : found->second.get();
}

FrameCache::Slot& FrameCache::look_up(const LoadInput& input, const std::string& path) {
    auto made = std::make_unique<Slot>();
    try {
        made->model = input.model ? input.model(path) : nullptr;
        if (input.model_taken) input.model_taken(path);
    } catch (...) {
        made->refused = std::current_exception();
    }
    const std::lock_guard lock(mutex_);
    auto& entry = slots_[path];
    if (!entry) entry = std::move(made);
    return *entry;
}

std::string FrameCache::attached_path(const data::Catalog& catalog, const std::string& hardpoint) {
    {
        const std::lock_guard lock(mutex_);
        const auto found = attached_.find(hardpoint);
        if (found != attached_.end()) return found->second;
    }
    Report discard;
    auto object = resolve(catalog, hardpoint, data::Category::hardpoint, hardpoint, "Model_To_Attach", discard);
    const auto name = object ? object->text("Model_To_Attach") : std::string{};
    auto path = name.empty() ? std::string{} : model_path(name);
    const std::lock_guard lock(mutex_);
    return attached_.try_emplace(hardpoint, std::move(path)).first->second;
}

// The helper threads of one load, each with a loader of its own. The loading thread hands out the models: it alone calls
// the caller's lookup, and it looks a new model up only when no earlier type of the batch can still ask for one, which is
// the order of a serial load.
class DecodeCrew final {
public:
    using Batch = std::span<const std::pair<std::string, UnitKind>>;

    DecodeCrew(const Loader& parent, const UnitTables& tables, const LoadInput& input, FrameCache& models, const unsigned threads)
        : input_(input), models_(models) {
        for (unsigned index = 0; index < threads; ++index) members_.push_back(std::make_unique<Member>(*this, parent, tables));
        asks_.reserve(threads);
        auto* const recording = core::load_profile::active;
        // Whatever a start throws, the helpers that run already are enough: fewer helpers, the same result.
        try {
            for (unsigned index = 0; index < threads; ++index) {
                auto& member = *members_[index];
                if (auto* const hook = crew_step_hook.load()) hook(CrewStep::start, index);
                if (recording != nullptr) {
                    member.recording.emplace();
                    member.recording->detailed = recording->detailed;
                }
                member.thread = std::thread([this, &member] { help(member); });
                ++helpers_;
            }
        } catch (...) {
        }
    }
    ~DecodeCrew() {
        {
            const std::lock_guard lock(mutex_);
            stopping_ = true;
        }
        changed_.notify_all();
        for (auto& member : members_) if (member->thread.joinable()) member->thread.join();
        // The helpers' phase times join the report of the thread that ran the load. They are diagnostics: a helper whose
        // times cannot be added is left out of the report.
        if (core::load_profile::active == nullptr) return;
        for (unsigned index = 0; index < helpers_; ++index) {
            try {
                if (auto* const hook = crew_step_hook.load()) hook(CrewStep::merge, index);
                if (members_[index]->recording) core::load_profile::merge(*core::load_profile::active, *members_[index]->recording);
            } catch (...) {
            }
        }
    }
    DecodeCrew(const DecodeCrew&) = delete;
    DecodeCrew& operator=(const DecodeCrew&) = delete;

    [[nodiscard]] unsigned helpers() const noexcept { return helpers_; }

    // Decodes the batch; row i belongs to type i. A type that failed keeps its error; after it, and after a cancel, rows may
    // be missing.
    void run(const Batch batch, std::vector<DecodedType>& rows) {
        rows.clear();
        rows.resize(batch.size());
        progress_.assign(batch.size(), {});
        {
            const std::lock_guard lock(mutex_);
            batch_ = batch;
            rows_ = &rows;
            next_ = 0;
            limit_ = batch.size();
            busy_ = helpers_;
            ++round_;
        }
        changed_.notify_all();
        serve();
    }

private:
    struct Member final : ModelDesk {
        Member(DecodeCrew& owner, const Loader& parent, const UnitTables& shared) : crew(owner), loader(parent, tables, report, *this) {
            // All a type's decode reads of the tables.
            tables.domain = shared.domain;
            tables.campaign_scene = shared.campaign_scene;
            tables.categories = shared.categories;
            tables.properties = shared.properties;
        }
        FrameCache::Slot& ask(const std::string& path, const bool more) override { return crew.ask(row, path, more); }
        void settle() override { crew.settle(row); }
        DecodeCrew& crew;
        std::size_t row{};
        UnitTables tables;
        Report report;
        Loader loader;
        std::optional<core::load_profile::Recording> recording;
        std::thread thread;
    };
    // A type of the batch: `settled` once it asks for no further new model.
    struct Progress final { bool settled{}; };
    struct Ask final {
        std::size_t row{};
        const std::string* path{};
        bool more{};
        FrameCache::Slot* answer{};
        bool dropped{};
    };
    struct Dropped final {}; // unwinds a type the load no longer needs

    [[nodiscard]] bool cancelled() const noexcept {
        return input_.cancel != nullptr && input_.cancel->load(std::memory_order_acquire);
    }

    FrameCache::Slot& ask(const std::size_t row, const std::string& path, const bool more) {
        Ask request;
        request.row = row;
        request.path = &path;
        request.more = more;
        std::unique_lock lock(mutex_);
        asks_.push_back(&request); // one per helper at most: the room is reserved
        served_.notify_one();
        answered_.wait(lock, [&] { return request.answer != nullptr || request.dropped; });
        if (request.dropped) throw Dropped{};
        return *request.answer;
    }

    void settle(const std::size_t row) {
        const std::lock_guard lock(mutex_);
        if (std::exchange(progress_[row].settled, true)) return;
        served_.notify_one();
    }

    // The loading thread's part of a batch: answers the helpers until all of them are done.
    void serve() {
        std::exception_ptr failure;
        std::size_t row = 0; // no type before it can still ask for a new model
        std::unique_lock lock(mutex_);
        for (;;) {
            while (row < limit_ && progress_[row].settled) ++row;
            // A type at or past the limit is not needed. A model that is known, or whose turn it is, can be handed out.
            const auto next = std::find_if(asks_.begin(), asks_.end(), [&](const Ask* request) {
                return request->row >= limit_ || request->row <= row || models_.find(*request->path) != nullptr;
            });
            if (next == asks_.end()) {
                if (busy_ == 0) break;
                served_.wait(lock);
                continue;
            }
            Ask& request = **next;
            asks_.erase(next);
            if (request.row >= limit_) {
                request.dropped = true;
                answered_.notify_all();
                continue;
            }
            auto* slot = models_.find(*request.path);
            if (slot == nullptr) {
                lock.unlock();
                try {
                    core::load_profile::Scope scope(core::load_profile::Phase::unit_frames);
                    slot = &models_.look_up(input_, *request.path);
                } catch (...) {
                    failure = std::current_exception();
                }
                lock.lock();
                // A serial load asks for nothing after the type whose lookup failed or was cancelled.
                if (slot == nullptr) limit_ = 0;
                else if (slot->refused || cancelled()) limit_ = std::min(limit_, request.row + 1);
            }
            if (slot != nullptr && !request.more) progress_[request.row].settled = true;
            request.answer = slot;
            request.dropped = slot == nullptr;
            answered_.notify_all();
        }
        if (failure) std::rethrow_exception(failure);
    }

    void work(Member& member) {
        for (;;) {
            {
                const std::lock_guard lock(mutex_);
                if (next_ >= limit_) return;
                if (cancelled()) {
                    limit_ = next_;
                    return;
                }
                member.row = next_++;
            }
            auto& row = (*rows_)[member.row];
            try {
                row = member.loader.decode(batch_[member.row].first, batch_[member.row].second);
                row.decoded = true;
            } catch (const Dropped&) {
            } catch (...) {
                row.error = std::current_exception();
            }
            const std::lock_guard lock(mutex_);
            progress_[member.row].settled = true;
            if (row.error) limit_ = std::min(limit_, member.row + 1);
            served_.notify_one();
        }
    }

    void help(Member& member) {
        if (member.recording) core::load_profile::active = &*member.recording;
        std::uint64_t seen = 0;
        for (;;) {
            {
                std::unique_lock lock(mutex_);
                changed_.wait(lock, [&] { return stopping_ || round_ != seen; });
                if (stopping_) break;
                seen = round_;
            }
            work(member);
            const std::lock_guard lock(mutex_);
            --busy_;
            served_.notify_one();
        }
        core::load_profile::active = nullptr;
    }

    const LoadInput& input_;
    FrameCache& models_;
    std::vector<std::unique_ptr<Member>> members_;
    unsigned helpers_{};
    std::mutex mutex_; // the batch, its progress and the asks
    std::condition_variable changed_;  // helpers: a new batch, or the end
    std::condition_variable served_;   // the loading thread: an ask, a settled type, a helper that is done
    std::condition_variable answered_; // helpers: an answer
    Batch batch_;
    std::vector<DecodedType>* rows_{};
    std::vector<Progress> progress_;
    std::vector<Ask*> asks_;
    std::size_t next_{};
    std::size_t limit_{}; // types from here on are not needed: an earlier one failed, or the load was cancelled
    unsigned busy_{};
    std::uint64_t round_{};
    bool stopping_{};
};

Loader::Loader(const LoadInput& input, UnitTables& tables, Report& report, const bool placement_index)
        : input_(input), tables_(tables), report_(report), placement_index_(placement_index),
          models_(std::make_shared<FrameCache>()) {
    if (input.filesystem && input.domain == sim::tactical::BattleDomain::space) {
        fixes_ = std::make_shared<RevisedFixes>(read_revised_fixes(*input.filesystem, input.catalog));
        for (const auto& note : fixes_->notes) report.note("RevisedFixes.xml", "Space_Route_Box", "", note);
    }
    auto digests = std::make_shared<std::map<std::string, std::string>>();
    for (const auto& file : input.catalog->registry_files())
        if (file.source && file.input_sha256) digests->emplace(file.source->logical_path, *file.input_sha256);
    xml_digests_ = std::move(digests);
}

Loader::Loader(const Loader& parent, UnitTables& tables, Report& report, ModelDesk& desk)
        : input_(parent.input_), tables_(tables), report_(report), placement_index_(parent.placement_index_), helper_(true), desk_(&desk),
          fixes_(parent.fixes_), xml_digests_(parent.xml_digests_), models_(parent.models_) {}

Loader::~Loader() = default;

DecodedType Loader::decode(const std::string& id, const UnitKind kind) {
    // What a type that threw left behind belongs to nobody.
    tables_.units.clear();
    tables_.hardpoint_health_defaults.clear();
    report_ = {};
    queue_.clear();
    queued_.clear();
    projectile_ids_.clear();
    wanted_projectiles_.clear();
    production_ids_.clear();
    priority_ids_.clear();
    asked_models_.clear();
    model_requests_.clear();
    load_unit(id, kind);
    DecodedType out;
    out.units = std::exchange(tables_.units, {});
    out.health_defaults = std::exchange(tables_.hardpoint_health_defaults, {});
    out.report = std::exchange(report_, {});
    out.queue = std::exchange(queue_, {});
    out.projectile_ids = std::exchange(projectile_ids_, {});
    out.production_ids = std::exchange(production_ids_, {});
    out.priority_ids = std::exchange(priority_ids_, {});
    out.models = std::exchange(model_requests_, {});
    return out;
}

void Loader::commit(DecodedType&& decoded) {
    // Only the first type of the load that asked for an unusable model reports it.
    std::set<std::size_t> reported;
    for (const auto& [path, row] : decoded.models)
        if (!asked_models_.insert(path).second && row) reported.insert(*row);
    for (std::size_t index = 0; index < decoded.report.unresolved.size(); ++index) {
        if (reported.contains(index)) continue;
        auto& row = decoded.report.unresolved[index];
        report_.missing(std::move(row.owner), std::move(row.field), std::move(row.value), std::move(row.reason));
    }
    for (auto& row : decoded.report.notes)
        report_.note(std::move(row.owner), std::move(row.field), std::move(row.value), std::move(row.reason));
    for (auto& [path, file] : decoded.report.inputs) report_.input(std::move(file));
    for (const auto& [id, kind] : decoded.queue) enqueue(id, kind);
    for (const auto& id : decoded.projectile_ids) want_projectile(id);
    for (auto& id : decoded.production_ids) production_ids_.push_back(std::move(id));
    for (const auto& id : decoded.priority_ids) want_priority_set(id);
    for (auto& row : decoded.health_defaults) add_health_default(std::move(row));
    for (auto& unit : decoded.units) tables_.units.push_back(std::move(unit));
}

void Loader::want_priority_set(const std::string& id) {
    if (std::none_of(priority_ids_.begin(), priority_ids_.end(), [&](const std::string& wanted) { return iequals(wanted, id); }))
        priority_ids_.push_back(id);
}

void Loader::add_health_default(HardpointHealthDefault row) {
    auto& rows = tables_.hardpoint_health_defaults;
    if (std::find(rows.begin(), rows.end(), row) == rows.end()) rows.push_back(std::move(row));
}

unsigned Loader::decode_threads() const {
    // Land rows also build companies and landing contacts, the placement index reads no model, the digest callback commits
    // to the order it is called in, and a tag trace records reads in that order.
    if (helper_ || placement_index_ || input_.digest || input_.domain != sim::tactical::BattleDomain::space
        || data::tag_trace::enabled()) return 1;
    if (input_.decode_threads != 0) return std::min(input_.decode_threads, most_threads);
    // Campaign preparation runs two such loads and the campaign root beside each other.
    return std::clamp(std::thread::hardware_concurrency() / 2U, 1U, 4U);
}

bool Loader::decode_queue(std::size_t& loaded) {
    auto threads = decode_threads();
    std::vector<DecodedType> rows;
    while (loaded < queue_.size()) {
        if (cancelled()) return false;
        const auto count = std::min(queue_.size() - loaded, most_batch);
        if (threads < 2 || count < least_batch) {
            const auto [id, kind] = queue_[loaded++];
            load_unit(id, kind);
            release_hint(id);
            continue;
        }
        if (!crew_) crew_ = std::make_unique<DecodeCrew>(*this, tables_, input_, *models_, threads);
        if (crew_->helpers() == 0) { // no thread could be started
            threads = 1;
            continue;
        }
        crew_->run(DecodeCrew::Batch(queue_).subspan(loaded, count), rows);
        for (std::size_t index = 0; index < count; ++index) {
            // What ends the load is what ends a serial one: the first type in queue order that failed or was not started.
            if (rows[index].error) std::rethrow_exception(rows[index].error);
            if (!rows[index].decoded) return false;
            const std::string id = queue_[loaded].first; // a commit may grow the queue
            ++loaded;
            commit(std::move(rows[index]));
            release_hint(id);
        }
    }
    return true;
}

} // namespace eawr::units::unit_tables_detail
