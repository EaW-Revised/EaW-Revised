#include "cli_retired_ai.hpp"

#include "eawr/campaign/galactic_ai_services.hpp"
#include "eawr/checkpoint/checkpoint.hpp"
#include "eawr/checkpoint/save_file.hpp"
#include "eawr/core/diagnostic.hpp"
#include "eawr/script/foc/galactic_ai.hpp"

#include <fstream>
#include <iterator>
#include <ostream>
#include <set>
#include <string>
#include <vector>

namespace sim_headless::cli {
namespace {
namespace ga = eawr::script::foc::galactic_ai;

const char* reason_text(const ga::NativeProviderFault reason) {
    return reason == ga::NativeProviderFault::result ? "1 (provider result fault)"
        : reason == ga::NativeProviderFault::deterministic_exception ? "2 (deterministic exception)" : "unknown";
}
} // namespace

int list_retired_ai(const std::span<const unsigned char> file_bytes, const std::string_view path, std::ostream& out, std::ostream& err) {
    using namespace eawr;
    auto expanded = checkpoint::expand_save_file(file_bytes, path);
    if (!expanded) { err << "list-retired-ai: " << core::format_diagnostic(expanded.error()) << '\n'; return 1; }
    auto parsed = checkpoint::parse_checkpoint(expanded.value(), path);
    if (!parsed) { err << "list-retired-ai: " << core::format_diagnostic(parsed.error()) << '\n'; return 1; }
    const auto* section = parsed.value().find(checkpoint::SectionId::galactic_ai);
    const auto* session = parsed.value().find(checkpoint::SectionId::session);
    if (!section) { err << "list-retired-ai: the save has no galactic AI section\n"; return 1; }
    auto saved = campaign::decode_galactic_ai_save(section->bytes);
    if (!saved) { err << "list-retired-ai: " << core::format_diagnostic(saved.error()) << '\n'; return 1; }
    if (!saved.value().state) { err << "list-retired-ai: the save holds no native AI state\n"; return 1; }
    auto lifecycle = ga::inspect_lifecycle_native_state(*saved.value().state);
    if (!lifecycle) { err << "list-retired-ai: " << core::format_diagnostic(lifecycle.error()) << '\n'; return 1; }
    const auto& state = lifecycle.value();
    out << "save: " << path << "\nsession section version: " << (session ? session->version : 0)
        << "\ncompleted tick: " << parsed.value().header.completed_tick << "\nAI players: " << state.players.size()
        << "\nretired providers: " << state.retired_providers.size() << '\n';
    out << "player\tai\ttype\tdifficulty\tretired\treason\n";
    std::set<eawr::sim::galactic::PlayerId> humans;
    for (const auto& row : state.players) {
        const auto retired = state.retired_providers.find(row.selected.player);
        out << row.selected.player << "\tyes\t" << row.selected.player_type << '\t' << row.selected.difficulty << '\t'
            << (retired != state.retired_providers.end() ? "yes" : "no") << '\t'
            << (retired != state.retired_providers.end() ? reason_text(retired->second) : "-") << '\n';
        if (row.selected.human) humans.insert(*row.selected.human);
    }
    for (const auto human : humans) out << human << "\tno\t(human player named by the AI rows; players with no AI row are not listed)\n";
    out << "tick and original diagnostic of a retirement are not stored in a save (observer log of the retiring session only)\n";
    return 0;
}

int run_list_retired_ai(const std::string_view save_path, std::ostream& out, std::ostream& err) {
    std::ifstream file{std::string(save_path), std::ios::binary};
    if (!file) { err << "list-retired-ai: cannot open " << save_path << '\n'; return 1; }
    const std::vector<unsigned char> bytes{std::istreambuf_iterator<char>(file), std::istreambuf_iterator<char>()};
    return list_retired_ai(bytes, save_path, out, err);
}

} // namespace sim_headless::cli
