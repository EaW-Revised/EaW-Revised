#include "eawr/net/network_introduction.hpp"
#include "eawr/core/stop_thread.hpp"
#include "relay_claim.hpp"
#include "relay_client_options.hpp"
#include "relay_https.hpp"
#include "relay_tls.hpp"

#include <mutex>
#include <thread>
#include <utility>

// Newcomer client of seat claims (relay_claim.hpp): short exchanges on a fresh connection, and one claim that waits for the host.
namespace eawr::net {
using namespace relay;
namespace {
using Clock = std::chrono::steady_clock;
core::Result<std::unique_ptr<TlsStream>> dial(const NetworkIntroductionOptions& options) {
    using Result = core::Result<std::unique_ptr<TlsStream>>;
    if (!client_options_valid(options, true)) return Result::failure(error(1519, "Invalid relay client options"));
    auto context = client_context(options.ca_file, options.certificate_sha256);
    if (!context) return Result::failure(context.error());
    const auto handle = connect_service(options.address, options.port, Clock::now() + options.timeout);
    if (handle == socket::invalid) return Result::failure(error(1519, "Relay service connection failed"));
    return Result::success(std::make_unique<TlsStream>(std::move(context).value(), handle, false, options.certificate_name,
        options.certificate_sha256, options.queue_bytes, options.queue_frames));
}
core::Diagnostic lost(const TlsStream& stream) {
    return stream.failure().value_or(error(stream.ready() ? 1528 : 1519, "Relay TLS connection failed"));
}
// Error frames only; empty for any other frame.
std::optional<core::Diagnostic> service_error(const Bytes& bytes) {
    if (bytes.size() < 2 || bytes[0] != 2) return error(1540, "Malformed relay response");
    if (static_cast<Kind>(bytes[1]) != Kind::error) return {};
    Reader reader{std::span(bytes).subspan(2)}; const auto number = reader.u32();
    return reader.done() && claim_error_number(number) ? claim_refusal(number) : error(1540, "Malformed relay refusal");
}
core::Result<Bytes> reply_to(TlsStream& stream, Bytes request, std::chrono::milliseconds timeout) {
    if (!stream.queue(std::move(request))) return core::Result<Bytes>::failure(error(1526, "Relay initial queue failed"));
    for (const auto deadline = Clock::now() + timeout; Clock::now() < deadline; std::this_thread::sleep_for(std::chrono::milliseconds(2))) {
        stream.pump();
        if (auto bytes = stream.receive()) {
            if (auto failed = service_error(*bytes)) return core::Result<Bytes>::failure(std::move(*failed));
            return core::Result<Bytes>::success(std::move(*bytes));
        }
        if (stream.failed()) return core::Result<Bytes>::failure(lost(stream));
    }
    return core::Result<Bytes>::failure(error(1528, "Relay request timed out"));
}
core::Result<Bytes> ask_once(const NetworkIntroductionOptions& options, Bytes request) {
    auto stream = dial(options);
    if (!stream) return core::Result<Bytes>::failure(stream.error());
    return reply_to(*stream.value(), std::move(request), options.timeout);
}
} // namespace

struct NetworkSeatClaim::Impl {
    std::unique_ptr<TlsStream> stream;
    Clock::time_point deadline{};
    mutable std::mutex mutex;
    std::optional<SeatClaimGrant> grant;
    std::optional<core::Diagnostic> failure;
    core::jthread worker;
    ~Impl() {
        worker.request_stop();
        if (worker.joinable()) worker.join();
    }
    void finish(std::optional<SeatClaimGrant> granted, std::optional<core::Diagnostic> failed) {
        std::lock_guard lock(mutex);
        grant = std::move(granted); failure = std::move(failed);
    }
    void settle(const Bytes& bytes) {
        if (auto failed = service_error(bytes)) { finish({}, std::move(failed)); return; }
        const auto result = static_cast<Kind>(bytes[1]) == Kind::claim_result
            ? parse_claim_result(Reader{std::span(bytes).subspan(2)}) : std::nullopt;
        if (!result) finish({}, error(1540, "Malformed relay claim response"));
        else if (result->reason != 0) finish({}, claim_refusal(result->reason));
        else finish(result->grant, {});
    }
    void run(core::stop_token stop) {
        for (auto heartbeat = Clock::now(); !stop.stop_requested(); std::this_thread::sleep_for(std::chrono::milliseconds(5))) {
            stream->pump();
            if (auto bytes = stream->receive()) { settle(*bytes); return; }
            if (stream->failed()) { finish({}, lost(*stream)); return; }
            const auto now = Clock::now();
            if (now >= deadline) { finish({}, claim_refusal(claim_unanswered)); return; }
            if (now - heartbeat >= std::chrono::seconds(5) && stream->queue(message(Kind::ping))) heartbeat = now;
        }
    }
};
NetworkSeatClaim::NetworkSeatClaim(std::unique_ptr<Impl> impl) : impl_(std::move(impl)) {}
NetworkSeatClaim::~NetworkSeatClaim() = default;

core::Result<SeatClaimSupport> NetworkSeatClaim::probe(NetworkIntroductionOptions options) {
    using Result = core::Result<SeatClaimSupport>;
    const auto reply = ask_once(options, message(Kind::claim_probe));
    if (!reply) return Result::failure(reply.error());
    Reader reader{std::span(reply.value()).subspan(2)}; const auto version = reader.u32();
    if (static_cast<Kind>(reply.value()[1]) != Kind::claim_ready || !reader.done()) return Result::failure(error(1540, "Malformed relay probe response"));
    if (version != claim_version) return Result::failure(claim_refusal(1521));
    return Result::success(SeatClaimSupport{});
}
core::Result<RunningGamePage> NetworkSeatClaim::running(NetworkIntroductionOptions options, std::string after, std::uint32_t limit) {
    if ((!after.empty() && !code_valid(after)) || limit == 0 || limit > 50)
        return core::Result<RunningGamePage>::failure(error(1519, "Invalid request for the running games"));
    auto request = message(Kind::running_list); string(request, after); u32(request, limit);
    const auto reply = ask_once(options, std::move(request));
    return reply ? running_page_decode(reply.value()) : core::Result<RunningGamePage>::failure(reply.error());
}
core::Result<SeatOfferList> NetworkSeatClaim::offers(NetworkIntroductionOptions options, const SeatClaimRequest& request) {
    using Result = core::Result<SeatOfferList>;
    auto frame = claim_seat_message({request.room, request.password, request.identity, request.name, request.build, request.content, 0, {}});
    if (request.password.size() > 128 || !parse_claim_seat(Reader{std::span(frame).subspan(2)})) return Result::failure(error(1519, "Invalid request to join"));
    // Older relays answer a look with an unversioned list, or treat it as a claim.
    if (const auto support = probe(options); !support) return Result::failure(support.error());
    const auto reply = ask_once(options, std::move(frame));
    if (!reply) return Result::failure(reply.error());
    Reader reader{std::span(reply.value()).subspan(2)};
    if (static_cast<Kind>(reply.value()[1]) == Kind::claim_result)
        if (const auto result = parse_claim_result(reader); result && result->reason != 0) return Result::failure(claim_refusal(result->reason));
    if (static_cast<Kind>(reply.value()[1]) == Kind::claim_offers) {
        if (reader.u32() != claim_version && reader.valid) return Result::failure(claim_refusal(1521));
        if (auto offers = parse_offers(reader); offers && reader.done()) return Result::success(std::move(*offers));
    }
    return Result::failure(error(1540, "Malformed relay claim response"));
}
core::Result<std::shared_ptr<NetworkSeatClaim>> NetworkSeatClaim::submit(NetworkIntroductionOptions options, const SeatClaimRequest& request) {
    using Result = core::Result<std::shared_ptr<NetworkSeatClaim>>;
    const ClaimRequest claim{request.room, request.password, request.identity, request.name, request.build, request.content, request.faction, request.kind};
    if (request.password.size() > 128 || request.faction == 0) return Result::failure(error(1519, "Invalid request to join"));
    auto frame = claim_seat_message(claim);
    if (!parse_claim_seat(Reader{std::span(frame).subspan(2)})) return Result::failure(error(1519, "Invalid request to join"));
    auto stream = dial(options);
    if (!stream) return Result::failure(stream.error());
    auto impl = std::make_unique<Impl>();
    impl->stream = std::move(stream).value();
    const auto reply = reply_to(*impl->stream, std::move(frame), options.timeout);
    if (!reply) return Result::failure(reply.error());
    if (static_cast<Kind>(reply.value()[1]) != Kind::claim_parked) {
        impl->settle(reply.value());
        return Result::failure(impl->failure.value_or(error(1540, "Malformed relay claim response"))); // nobody was asked yet: no grant
    }
    Reader reader{std::span(reply.value()).subspan(2)}; const auto wait = reader.u32();
    if (!reader.done() || wait == 0 || wait > 600000) return Result::failure(error(1540, "Malformed relay claim response"));
    impl->deadline = Clock::now() + std::chrono::milliseconds(wait) + options.timeout; // the relay ends it first
    auto* state = impl.get();
    impl->worker = core::jthread([state](core::stop_token stop) { state->run(stop); });
    return Result::success(std::shared_ptr<NetworkSeatClaim>(new NetworkSeatClaim(std::move(impl))));
}
core::Result<std::optional<SeatClaimGrant>> NetworkSeatClaim::result() const {
    using Result = core::Result<std::optional<SeatClaimGrant>>;
    std::lock_guard lock(impl_->mutex);
    return impl_->failure ? Result::failure(*impl_->failure) : Result::success(impl_->grant);
}
} // namespace eawr::net
