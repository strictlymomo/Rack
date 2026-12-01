#include <rack.hpp>


using namespace rack;

extern Model* modelStudioEngineer;
extern Model* modelCableList;


void init(Plugin* p) {
	p->addModel(modelStudioEngineer);
	p->addModel(modelCableList);
}
