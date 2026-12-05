#include <rack.hpp>

#include "SynthLibrary.hpp"


using namespace rack;

extern Model* modelStudioEngineer;
extern Model* modelCableList;


void init(Plugin* p) {
	studio_engineer::SynthLibrary::ensureLibraryDir();
	studio_engineer::SynthLibrary::shared().startBackgroundIndex();
	p->addModel(modelStudioEngineer);
	p->addModel(modelCableList);
}
