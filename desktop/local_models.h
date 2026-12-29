#ifndef FORADECK_LOCAL_MODELS_H
#define FORADECK_LOCAL_MODELS_H

#include "ContentModels.h"

class DesktopService;
class QWidget;

namespace local_models {
void open(DesktopService &service, QWidget *parent, model_task initial = model_task::visuals);
}

#endif
