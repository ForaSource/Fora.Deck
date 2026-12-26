#pragma once

// These commands navigate to the system's installed applications list. The
// operating system and the user choose the exact installation and any changes.
namespace installation_manager {
bool available();
bool open();
}
