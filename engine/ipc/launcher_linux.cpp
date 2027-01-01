#include "ipc/mftclient.h"

namespace qtx {

std::shared_ptr<HelperLauncher> makeHelperLauncher(std::string) { return nullptr; }
bool helperIsProtected(std::string) { return true; }

} // namespace qtx
