#ifndef G2O_BA_V2_LINUX_TRANSPORT_H
#define G2O_BA_V2_LINUX_TRANSPORT_H
#include "core.h"
#include <memory>
namespace g2o {
namespace ba_v2 {
std::unique_ptr<Transport> openLinuxDevice(const std::string &path);
}
} // namespace g2o
#endif
