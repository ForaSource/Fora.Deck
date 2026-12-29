#ifndef FORADECK_NTFS_PROVIDER_H
#define FORADECK_NTFS_PROVIDER_H

#include "ServicePipe.h"

namespace ntfs_provider {
bool process(service_protocol::operation command, service_protocol::Reader &input, service_pipe::Connection &channel);
}
#endif
