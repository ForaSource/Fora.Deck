#ifndef FORADECK_PLUGIN_MCP_H
#define FORADECK_PLUGIN_MCP_H

#include <QString>

class QJsonObject;

namespace foradeck {
int run_plugin_mcp(const QString &connection = {});
namespace detail {
QJsonObject desktop_tool_result(const QJsonObject &reply);
}
}

#endif
