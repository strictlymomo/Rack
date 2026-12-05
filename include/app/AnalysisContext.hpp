#pragma once
#include <cstdint>
#include <string>
#include <vector>

#include <app/common.hpp>


namespace rack {
namespace ui {
struct Menu;
} // namespace ui
namespace app {


struct ModuleWidget;


/** One module queued for insertion as a prompt chip in Sloppy Studio Engineer. */
struct ChatModuleRef {
	int64_t id = -1;
	std::string label;
};


/** Module ids for patch analysis. An empty list means the whole patch.
The same list applies to every module.
*/
void setAnalysisContext(const std::vector<int64_t>& moduleIds);
/** Returns ids that still exist in the engine. Removes missing ids. */
std::vector<int64_t> getAnalysisContext();
void clearAnalysisContext();
void removeModuleFromAnalysisContext(int64_t moduleId);

/** Appends modules to the analysis context and queues prompt chips ("Add to Chat"). */
int addModulesToChat(const std::vector<int64_t>& moduleIds);
int addModuleToChat(ModuleWidget* moduleWidget);
/** Adds the current selection to chat. */
int addSelectionToChat();

/** Returns and clears the queue of chips that Studio Engineer must insert. */
std::vector<ChatModuleRef> takePendingChatModules();
/** True when the user asked to reset chat context. Clears the latch. */
bool takeChatResetRequest();

bool isModuleInAnalysisContext(ModuleWidget* moduleWidget);
bool isSelectionTheAnalysisContext();
void setHoveredAnalysisModule(int64_t moduleId);
int64_t getHoveredAnalysisModule();
void clearHoveredAnalysisModule();

/** Command+A selects all modules. Command+Shift+A clears the selection.
Add to Chat uses Command+Option+A, and Ctrl+Alt+A on Windows and Linux.
*/
int analysisContextKey();
int analysisContextMods();

/** Adds "Add to Chat" and "Reset chat context" to a module menu or the selection menu.
Pass NULL to use the current selection.
*/
void appendAnalysisContextMenu(ui::Menu* menu, ModuleWidget* moduleWidget);


} // namespace app
} // namespace rack
