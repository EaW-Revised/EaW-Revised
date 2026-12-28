#pragma once

#include "eawr/campaign/setup.hpp"
#include "eawr/checkpoint/name_record.hpp"
#include "eawr/checkpoint/script_text_record.hpp"
#include "eawr/script/script_text.hpp"

#include <cstdint>
#include <memory>
#include <mutex>
#include <optional>
#include <span>
#include <string>
#include <utility>
#include <vector>

namespace eawr::data { class Catalog; }
namespace eawr::campaign { class CampaignSetupPlan; }
namespace eawr::vfs { class Vfs; }

namespace eawr::platform {

using HostedScripts = std::pair<std::uint8_t, std::shared_ptr<const script::ScriptModules>>; // script_host_* bit, modules

// The script text record of these story and object scripts; the AI's are left out, because the AI plans anew after a mod update.
// `files` is where the modules were read from: it says which scripts are the original game's. No size limit is applied yet.
[[nodiscard]] core::Result<checkpoint::ScriptTextRecord> saved_script_texts(const vfs::Vfs& files, std::span<const HostedScripts> scripts);

// The name record (checkpoint/name_record.hpp) and the script text record (checkpoint/script_text_record.hpp) of one prepared
// campaign. The names are copied while the campaign is prepared; the classes, fingerprints, script checksums and texts are worked
// out on the first save, by the thread that writes the file, and the finished sections are kept for the later saves.
class SaveNames final {
public:
    using Rows = std::vector<std::pair<std::string, sim::galactic::TypeId>>;
    struct Source {
        Rows script_types, unused_types, planet_types; // the identities the scripts hold, beyond the plan's own
        std::vector<campaign::NumberedAbility> abilities;
        std::vector<HostedScripts> scripts;
        std::shared_ptr<const data::Catalog> catalog;
        std::shared_ptr<const vfs::Vfs> files;
    };
    SaveNames(Source source, const campaign::CampaignSetupPlan& plan);
    // Finished records, for a campaign that was not prepared from installed files.
    explicit SaveNames(const checkpoint::NameRecord& record, std::optional<checkpoint::ScriptTextRecord> texts = {});
    ~SaveNames();
    SaveNames(const SaveNames&) = delete;
    SaveNames& operator=(const SaveNames&) = delete;

    // Null when no correct record can be made (reported once in the degradation ledger): the save is then written without one.
    // Thread safe; never throws.
    [[nodiscard]] std::shared_ptr<const checkpoint::Section> section() const noexcept;
    // The same for the script texts. Either record is written without the other when only one can be made.
    [[nodiscard]] std::shared_ptr<const checkpoint::Section> script_texts() const noexcept;

private:
    void make() const; // caller holds mutex_
    void make_names() const;
    void make_script_texts() const;

    mutable std::mutex mutex_;
    mutable bool made_{};
    mutable Source source_; // released once the sections are made
    mutable checkpoint::NameRecord record_;
    mutable std::string problem_;
    mutable std::optional<checkpoint::ScriptTextRecord> texts_;
    mutable std::shared_ptr<const checkpoint::Section> section_, script_texts_;
};

} // namespace eawr::platform
