#ifndef FORADECK_PROFILE_VIEW_H
#define FORADECK_PROFILE_VIEW_H

#include "UiRegistry.h"

class DesktopService;
struct app_record;
namespace archive {
struct report;
}

QWidget *profile_view(const ui_context &context, QWidget *parent);
void show_library_health(const ui_context &context);
void select_profile_restore(const ui_context &context, QWidget *parent);
enum class transfer_links { applications, saved_files };
void preview_transferred_paths(const ui_context &context, QWidget *parent, const archive::report &transfer,
                               transfer_links links = transfer_links::applications);
void select_application_replacement(DesktopService *service, const app_record &record, QWidget *parent);

#endif
