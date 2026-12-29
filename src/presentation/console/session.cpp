#include "eawr/presentation/console/session.hpp"
#include "movement_internal.hpp"

#include <algorithm>
#include <cctype>
#include <cstddef>
#include <cstdint>
#include <string>
#include <utility>

namespace eawr::presentation::console {
namespace {

constexpr std::size_t list_line_limit = 100;
constexpr std::size_t history_line_limit = 512;

std::string lower_copy(std::string_view text) {
    std::string out;
    out.reserve(text.size());
    for (const unsigned char c : text) out.push_back(static_cast<char>(std::tolower(c)));
    return out;
}

std::string trimmed(std::string_view text) {
    while (!text.empty() && std::isspace(static_cast<unsigned char>(text.front()))) text.remove_prefix(1);
    while (!text.empty() && std::isspace(static_cast<unsigned char>(text.back()))) text.remove_suffix(1);
    return std::string(text);
}

std::string quoted_if_needed(const std::string& name) {
    if (name.find_first_of(" \t") == std::string::npos) return name;
    return "\"" + name + "\"";
}

// Where the word being typed starts: after the last unquoted blank, or the end of the line when it ends in one.
std::size_t word_start_of(const std::string_view line) {
    bool quoted = false;
    bool in_word = false;
    std::size_t current = 0;
    for (std::size_t at = 0; at < line.size(); ++at) {
        const char c = line[at];
        if (c == '"') {
            if (!in_word) { in_word = true; current = at; }
            quoted = !quoted;
        } else if (!quoted && std::isspace(static_cast<unsigned char>(c))) {
            in_word = false;
        } else if (!in_word) {
            in_word = true;
            current = at;
        }
    }
    return in_word ? current : line.size();
}

std::string syntax_of(const Command& command) {
    std::string text = command.name;
    for (const auto& argument : command.arguments) {
        text += argument.optional ? " [" : " <";
        text += argument.name;
        text += argument.optional ? "]" : ">";
    }
    return text;
}

// The core commands, then the running mode's own (DC-6 #9035: a battle's command set).
std::vector<const Command*> all_commands(const ConsoleHost& host) {
    std::vector<const Command*> commands;
    for (const auto& command : core_commands()) commands.push_back(&command);
    for (const auto& command : host.mode_commands()) commands.push_back(&command);
    return commands;
}

const Command* find_any(const ConsoleHost& host, const std::string_view name) {
    if (const Command* command = find_command(core_commands(), name)) return command;
    return find_command(host.mode_commands(), name);
}

// What the host says about the running mode, asked once for a whole pass over the commands: the viewer answers the cheat
// question from the battle's full facts, which is too much work for every command of every keystroke (#9058).
class Offer {
public:
    explicit Offer(const ConsoleHost& host) : context_(host.context()), multiplayer_(host.multiplayer()),
        host_cheats_(host.host_cheats()), humans_(host.humans()) {}
    [[nodiscard]] bool allows(const Command& command) const {
        return permitted(command, context_, multiplayer_, host_cheats_, humans_);
    }
    [[nodiscard]] bool closed() const noexcept { return multiplayer_ && !host_cheats_; }

private:
    Context context_;
    bool multiplayer_;
    bool host_cheats_;
    unsigned humans_;
};

// The commands this context offers, each name and alias a candidate.
std::vector<Name> command_names(const ConsoleHost& host) {
    const Offer offer(host);
    std::vector<Name> names;
    std::uint64_t id = 0;
    for (const Command* entry : all_commands(host)) {
        const Command& command = *entry;
        if (!offer.allows(command)) continue;
        const std::string help = host.text(command.help_key);
        names.push_back({command.name, help, id});
        for (const auto& alias : command.aliases) names.push_back({alias, help, id});
        for (const auto& alias : retail_aliases()) {
            if (alias.command == command.name && (alias.contexts & static_cast<unsigned>(host.context())) != 0)
                names.push_back({std::string(alias.alias), help, id});
        }
        ++id;
    }
    return names;
}

struct ListKind {
    std::string_view word;
    ArgumentType type;
};
constexpr std::array<ListKind, 6> list_kinds{{
    {"factions", ArgumentType::faction}, {"planets", ArgumentType::planet}, {"types", ArgumentType::type},
    {"fleets", ArgumentType::fleet}, {"units", ArgumentType::unit}, {"events", ArgumentType::event}}};

std::vector<Name> candidate_names(const std::vector<std::string>& before, const ConsoleHost& host) {
    if (before.empty()) return command_names(host);
    const Command* command = find_any(host, before.front());
    if (command == nullptr) return {};
    const std::size_t index = before.size() - 1;
    if (index >= command->arguments.size()) return {};
    const Argument& spec = command->arguments[index];
    switch (spec.type) {
    case ArgumentType::boolean: return {{"on", {}, 0}, {"off", {}, 1}};
    case ArgumentType::point: return {{"cursor", {}, 0}, {"camera", {}, 1}};
    case ArgumentType::fleet:
    case ArgumentType::unit: {
        auto names = host.names().names(spec.type);
        names.push_back({"sel", {}, 0});
        return names;
    }
    case ArgumentType::faction: {
        auto names = host.names().names(spec.type);
        names.erase(std::remove_if(names.begin(), names.end(), [](const Name& name) { return name.name == "me"; }), names.end());
        return names;
    }
    case ArgumentType::planet:
    case ArgumentType::type:
    case ArgumentType::event: return host.names().names(spec.type);
    case ArgumentType::text:
        if (command->name == "movement") return movement::choices(index == 0 ? "" : lower_copy(before[1]));
        if (command->name == "help") return command_names(host);
        if (command->name == "list" && index == 0) {
            std::vector<Name> names{{"commands", {}, 0}};
            std::uint64_t id = 1;
            for (const auto& kind : list_kinds) names.push_back({std::string(kind.word), {}, id++});
            return names;
        }
        return {};
    case ArgumentType::integer:
    case ArgumentType::number:
    case ArgumentType::file: break;
    }
    return {};
}

} // namespace

const std::vector<Command>& ConsoleHost::mode_commands() const {
    static const std::vector<Command> none;
    return none;
}

void Session::restore_history(const std::vector<std::string>& lines) {
    for (const auto& line : lines) history_.add(line);
}

void Session::emit(ConsoleHost& host, const Level level, const std::string_view text) {
    std::size_t begin = 0;
    while (begin <= text.size()) {
        const auto end = text.find('\n', begin);
        const auto piece = text.substr(begin, end == std::string_view::npos ? std::string_view::npos : end - begin);
        if (!piece.empty()) {
            output_.append(level, std::string(piece));
            host.log(piece);
        }
        if (end == std::string_view::npos) break;
        begin = end + 1;
    }
}

bool Session::poll(ConsoleHost& host) {
    const auto notices = host.take_notices();
    for (const auto& notice : notices) emit(host, Level::error, notice);
    return !notices.empty();
}

void Session::welcome(ConsoleHost& host) {
    if (welcomed_) return;
    welcomed_ = true;
    emit(host, Level::info, host.text("TEXT_EAWR_CONSOLE_WELCOME"));
}

void Session::execute(const std::string_view raw_line, ConsoleHost& host) {
    const std::string line = trimmed(raw_line);
    if (line.empty()) return;
    reset_completion();
    emit(host, Level::log, "> " + line);
    const auto finish = [&] { history_.add(line); };
    const auto fail = [&](const std::string_view key, const std::string_view detail = {}) {
        std::string text = host.text(key);
        if (!detail.empty()) text += ": " + std::string(detail);
        emit(host, Level::error, text);
        finish();
    };
    const Offer offer(host);
    if (offer.closed()) return fail("TEXT_EAWR_CONSOLE_ERROR_MULTIPLAYER");
    const auto tokens = tokenize(line);
    if (!tokens.error.empty()) return fail("TEXT_EAWR_CONSOLE_ERROR_SYNTAX");
    if (tokens.values.empty()) return finish();
    const Command* command = find_any(host, tokens.values.front());
    if (command == nullptr) {
        emit(host, Level::error, host.text("TEXT_EAWR_CONSOLE_ERROR_UNKNOWN") + ": " + tokens.values.front());
        const auto closest = resolve(tokens.values.front(), command_names(host));
        std::string list;
        const auto add = [&](const Name& name) { list += (list.empty() ? "" : ", ") + name.name; };
        if (closest.value) add(*closest.value);
        else for (const auto& name : closest.suggestions) add(name);
        if (!list.empty()) emit(host, Level::info, host.text("TEXT_EAWR_CONSOLE_CLOSEST") + " " + list);
        return finish();
    }
    if (!offer.allows(*command))
        return fail("TEXT_EAWR_CONSOLE_ERROR_CONTEXT");
    if (find_command(core_commands(), tokens.values.front()) == nullptr) {
        // The mode parses and runs its own line (names, the permission, its command path) and says what happened.
        const auto outcome = host.run_mode_command(line);
        if (!outcome.text.empty()) emit(host, outcome.refused ? Level::error : Level::info, outcome.text);
        return finish();
    }
    const std::vector<std::string> args(tokens.values.begin() + 1, tokens.values.end());
    const auto parsed = parse_arguments(*command, args, host.names());
    if (!parsed.error.empty()) {
        emit(host, Level::error, host.text(parsed.error));
        emit(host, Level::info, host.text("TEXT_EAWR_CONSOLE_USAGE") + " " + syntax_of(*command));
        if (!parsed.suggestions.empty()) {
            std::string list;
            for (const auto& name : parsed.suggestions) list += (list.empty() ? "" : ", ") + name.name;
            emit(host, Level::info, host.text("TEXT_EAWR_CONSOLE_CLOSEST") + " " + list);
        }
        return finish();
    }

    if (command->name == "help") {
        if (args.empty()) {
            emit(host, Level::info, host.text("TEXT_EAWR_CONSOLE_HELP_HEADER"));
            for (const Command* entry : all_commands(host)) {
                const Command& item = *entry;
                if (!offer.allows(item)) continue;
                std::string row = "  " + item.name;
                auto aliases = item.aliases;
                for (const auto& alias : retail_aliases()) {
                    if (alias.command == item.name && (alias.contexts & static_cast<unsigned>(host.context())) != 0)
                        aliases.emplace_back(alias.alias);
                }
                if (!aliases.empty()) {
                    row += " (";
                    for (std::size_t at = 0; at < aliases.size(); ++at) row += (at == 0 ? "" : ", ") + aliases[at];
                    row += ")";
                }
                emit(host, Level::info, row + "  " + host.text(item.help_key));
            }
        } else {
            const Command* item = find_any(host, args.front());
            if (item == nullptr || !offer.allows(*item)) {
                emit(host, Level::error, host.text("TEXT_EAWR_CONSOLE_ERROR_UNKNOWN") + ": " + args.front());
            } else {
                emit(host, Level::info, host.text("TEXT_EAWR_CONSOLE_USAGE") + " " + syntax_of(*item));
                emit(host, Level::info, host.text(item->help_key));
            }
        }
    } else if (command->name == "list") {
        const std::string kind = lower_copy(args.front());
        const std::string prefix = lower_copy(args.size() > 1 ? args[1] : std::string());
        std::vector<Name> names;
        bool fleet_kind = false;
        if (kind == "commands") {
            names = command_names(host);
        } else {
            const auto found = std::find_if(list_kinds.begin(), list_kinds.end(),
                                            [&](const ListKind& entry) { return entry.word == kind; });
            if (found == list_kinds.end()) {
                emit(host, Level::error, host.text("TEXT_EAWR_CONSOLE_ERROR_ARGUMENT") + ": " + args.front());
                std::string kinds = "commands";
                for (const auto& entry : list_kinds) kinds += ", " + std::string(entry.word);
                emit(host, Level::info, host.text("TEXT_EAWR_CONSOLE_LIST_KINDS") + " " + kinds);
                return finish();
            }
            names = host.names().names(found->type);
            fleet_kind = found->type == ArgumentType::fleet;
        }
        // The galaxy names only the fleets its map shows the local player: say how many there are, whatever the prefix.
        if (fleet_kind) emit(host, Level::info, std::to_string(names.size()) + " " + host.text("TEXT_EAWR_CONSOLE_LIST_VISIBLE_FLEETS"));
        names.erase(std::remove_if(names.begin(), names.end(), [&](const Name& name) {
            return !prefix.empty() && lower_copy(name.name).rfind(prefix, 0) != 0;
        }), names.end());
        std::sort(names.begin(), names.end(), [](const Name& a, const Name& b) {
            const auto left = lower_copy(a.name);
            const auto right = lower_copy(b.name);
            return left != right ? left < right : a.id < b.id;
        });
        if (names.empty()) {
            emit(host, Level::info, host.text("TEXT_EAWR_CONSOLE_LIST_NONE"));
        } else {
            const std::size_t shown = std::min(names.size(), list_line_limit);
            for (std::size_t at = 0; at < shown; ++at) {
                const auto& name = names[at];
                emit(host, Level::info, "  " + name.name + (name.display.empty() || name.display == name.name ? "" : "  " + name.display));
            }
            if (names.size() > shown)
                emit(host, Level::info, "  ... " + std::to_string(names.size() - shown) + " " + host.text("TEXT_EAWR_CONSOLE_LIST_MORE"));
        }
    } else if (command->name == "clear") {
        output_.clear();
    } else if (command->name == "history") {
        auto count = parsed.values.front().number.value_or(20);
        if (count < 0) count = 0;
        const auto& lines = history_.lines();
        if (lines.empty() || count == 0) {
            emit(host, Level::info, host.text("TEXT_EAWR_CONSOLE_HISTORY_EMPTY"));
        } else {
            const std::size_t wanted = static_cast<std::uint64_t>(count) >= lines.size() ? lines.size() : static_cast<std::size_t>(count);
            for (std::size_t at = lines.size() - wanted; at < lines.size(); ++at) emit(host, Level::info, "  " + lines[at]);
        }
    } else if (command->name == "fps") {
        const auto shown = host.set_perf_overlay(parsed.values.front().boolean);
        if (!shown) emit(host, Level::warning, host.text("TEXT_EAWR_CONSOLE_FPS_NONE"));
        else emit(host, Level::info, host.text(*shown ? "TEXT_EAWR_CONSOLE_FPS_ON" : "TEXT_EAWR_CONSOLE_FPS_OFF"));
    } else if (command->name == "version") {
        emit(host, Level::info, host.version());
    } else if (command->name == "cheats") {
        if (!host.game_active()) {
            emit(host, Level::info, host.text("TEXT_EAWR_CONSOLE_NO_ACTIVE_GAME"));
        } else {
            const CheatStatus status = host.cheats();
            emit(host, status.used ? Level::warning : Level::info,
                 host.text(status.used ? "TEXT_EAWR_CONSOLE_CHEATS_USED"
                           : status.permitted && host.multiplayer() ? "TEXT_EAWR_CONSOLE_CHEATS_HOST_ALLOWED" // DC-7 #8374
                           : status.permitted ? "TEXT_EAWR_CONSOLE_CHEATS_PERMITTED" : "TEXT_EAWR_CONSOLE_CHEATS_OFF"));
        }
    }
    finish();
}

Completion Session::completion(const std::string_view line, const ConsoleHost& host) const {
    Completion result;
    result.word_start = word_start_of(line);
    std::string_view partial = line.substr(result.word_start);
    if (!partial.empty() && partial.front() == '"') partial.remove_prefix(1);
    if (!partial.empty() && partial.back() == '"') partial.remove_suffix(1);
    const auto before = tokenize(line.substr(0, result.word_start));
    if (!before.error.empty()) return result;
    if (before.values.empty() && partial.empty()) {
        // An empty line offers each command once, by its own name: the running mode's first (DC-6 #9035: a battle's
        // `money spawn kill reveal speed` lead the row), then the core set, in registry order.
        std::uint64_t id = 0;
        const Offer offer(host);
        const auto add = [&](const std::vector<Command>& commands) {
            for (const auto& command : commands)
                if (offer.allows(command))
                    result.matches.push_back({command.name, host.text(command.help_key), id++});
        };
        add(host.mode_commands());
        add(core_commands());
        return result;
    }
    const auto names = candidate_names(before.values, host);
    if (names.empty()) return result;
    auto matches = ::eawr::presentation::console::complete(partial, names, names.size());
    if (!partial.empty()) {
        const std::string key = lower_copy(partial);
        const auto prefixed = std::stable_partition(matches.begin(), matches.end(),
            [&](const Name& name) { return lower_copy(name.name).rfind(key, 0) == 0 || (name.faction_hint && std::to_string(name.id).rfind(key, 0) == 0); });
        if (prefixed != matches.begin()) matches.erase(prefixed, matches.end());
    }
    result.matches = std::move(matches);
    return result;
}

void Session::reset_completion() {
    tab_result_.clear();
    tab_prefix_.clear();
    tab_values_.clear();
    tab_index_ = 0;
}

std::string Session::complete(const std::string_view line, const ConsoleHost& host, const bool backwards) {
    const std::string current(line);
    if (!tab_values_.empty() && current == tab_result_) {
        const std::size_t count = tab_values_.size();
        tab_index_ = backwards ? (tab_index_ + count - 1) % count : (tab_index_ + 1) % count;
    } else {
        const auto found = completion(line, host);
        if (found.matches.empty()) {
            reset_completion();
            return current;
        }
        tab_prefix_ = current.substr(0, found.word_start);
        tab_values_.clear();
        for (const auto& match : found.matches) tab_values_.push_back(quoted_if_needed(match.name));
        tab_index_ = backwards ? tab_values_.size() - 1 : 0;
    }
    tab_result_ = tab_prefix_ + tab_values_[tab_index_] + (tab_values_.size() == 1 ? " " : "");
    return tab_result_;
}

std::string serialize_history(const History& history, const std::size_t limit) {
    const auto& lines = history.lines();
    const std::size_t first = lines.size() > limit ? lines.size() - limit : 0;
    std::string text;
    for (std::size_t at = first; at < lines.size(); ++at) {
        if (lines[at].empty() || lines[at].find_first_of("\r\n") != std::string::npos) continue;
        text += lines[at];
        text += '\n';
    }
    return text;
}

std::vector<std::string> parse_history(const std::string_view text, const std::size_t limit) {
    std::vector<std::string> lines;
    std::size_t begin = 0;
    while (begin < text.size()) {
        auto end = text.find('\n', begin);
        if (end == std::string_view::npos) end = text.size();
        std::string line(text.substr(begin, end - begin));
        begin = end + 1;
        if (!line.empty() && line.back() == '\r') line.pop_back();
        if (line.empty() || line.size() > history_line_limit) continue;
        if (std::any_of(line.begin(), line.end(), [](const char c) { return static_cast<unsigned char>(c) < 32; })) continue;
        if (!lines.empty() && lines.back() == line) continue; // #13446: before the limit, so repeats take no place
        lines.push_back(std::move(line));
    }
    if (lines.size() > limit) lines.erase(lines.begin(), lines.end() - static_cast<std::ptrdiff_t>(limit));
    return lines;
}

} // namespace eawr::presentation::console
