#pragma once
#include <cstdint>
#include <vector>

#include <app/common.hpp>


namespace rack {
namespace ui {
struct Menu;
} // namespace ui
namespace app {


struct ModuleWidget;


/** Module ids for patch analysis. An empty list means the whole patch.
The same list applies to every module.
*/
void setAnalysisContext(const std::vector<int64_t>& moduleIds);
/** Returns ids that still exist in the engine. Removes missing ids. */
std::vector<int64_t> getAnalysisContext();
void clearAnalysisContext();

/** Sets the context from the current module selection. Returns the count. */
int setAnalysisContextFromSelection();
/** Sets the context to one module. A selected module uses the whole selection. */
int setAnalysisContextFromModule(ModuleWidget* moduleWidget);

bool isModuleInAnalysisContext(ModuleWidget* moduleWidget);
bool isSelectionTheAnalysisContext();
void setHoveredAnalysisModule(int64_t moduleId);
int64_t getHoveredAnalysisModule();
void clearHoveredAnalysisModule();

/** Command+A selects all modules. Command+Shift+A clears the selection.
The analysis context uses Command+Option+A, and Ctrl+Alt+A on Windows and Linux.
*/
int analysisContextKey();
int analysisContextMods();

/** Adds "Set as analysis context" to a module menu or the selection menu.
Pass NULL to use the current selection.
*/
void appendAnalysisContextMenu(ui::Menu* menu, ModuleWidget* moduleWidget);


} // namespace app
} // namespace rack
