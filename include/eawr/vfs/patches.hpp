#pragma once

#include <cstdint>
#include <map>
#include <memory>
#include <string>
#include <vector>

// Submod patches (docs/submod-patches.md): small `.eawpatch` files that a mount merges over the mods' own files in memory.
namespace eawr::vfs {

// Where a mod layer keeps its patch files and the code they add, as a canonical path.
inline constexpr const char* patch_folder = "data/eawr/patches/";

enum class PatchState : std::uint8_t {
    applied, // every change of the feature is in the mounted files
    skipped, // switched off by name; nothing of it is in the mounted files
    failed,  // does not fit the mods; nothing of it is in the mounted files
};

// An earlier feature whose text a change replaced, and what stood there, shortened (nothing for an <append>).
struct PatchTake {
    std::string feature; // PatchFeature::id()
    std::string before;
};

// One change a feature made, for the views that show who changes what. A change that was already there is none.
struct PatchEdit {
    std::string path;     // canonical path of the file
    std::string action;   // set, add, remove, replace, edit or append, as the patch file has it
    std::string place;    // the address, or the functions of an <append>; empty for <edit>
    std::string before;   // the value or text it found, shortened; empty when there was none
    std::string after;    // what it put there, shortened
    std::vector<PatchTake> replaces; // each earlier feature once; `before` is the value of the first
};

// One patch file: it applies completely or not at all.
struct PatchFeature {
    std::string name; // the file name below the patch folder without its extension, lower case
    std::string layer_id;
    PatchState state{PatchState::applied};
    bool identical_append{}; // at least one <append> was already in the mod
    std::string problem;            // why it failed: file, change, what was expected and what was found
    std::vector<std::string> files; // canonical paths it changed
    std::vector<std::string> notes; // changes that were already there, values of a weaker submod it replaced
    std::vector<PatchEdit> edits;
    // Path -> the file as this layer's patches make it. Only the last feature of a layer that changes a file has it.
    std::map<std::string, std::shared_ptr<const std::string>> merged;

    // Two submods may use one name. A file name holds no ':', so no name looks like an id.
    [[nodiscard]] std::string id() const { return layer_id + ':' + name; }
};

// A patch file made from a submod's edited full copy (Vfs::draft_patch).
struct PatchDraft {
    std::string problem; // empty: `text` merges to what the edited copy says
    std::string text;    // the .eawpatch file
    std::uint64_t changes{};
    std::string base_layer; // whose file it changes
    std::vector<std::string> notes;
};

// Features left out of every later mount, in any case: an id leaves out that one feature, a bare name the features of that name
// in every submod. A program calls it once, before it mounts anything; an empty list clears it.
void skip_patch_features(std::vector<std::string> names);

// What is wrong with a merged script, or an empty text. The file system knows no Lua, so the program brings the compiler.
using ScriptCheck = std::string (*)(const std::string& path, const std::string& text);

// From then on a merged script that `check` refuses makes its feature fail, and a mount with a feature that failed is
// refused with every problem in its message. The game calls it once, before it mounts anything: a player never starts with
// half a submod unknowingly. Tools that only look at files leave it off. A null check turns it off.
void refuse_unfit_patches(ScriptCheck check);

// The same check without the refusal: a feature whose merged script does not compile fails, and the mount goes on. For the
// programs that tell a player or an author what fits.
void check_patched_scripts(ScriptCheck check);

// The features the last mount was refused for; empty after a mount that went through.
[[nodiscard]] std::vector<PatchFeature> refused_patch_features();

} // namespace eawr::vfs
