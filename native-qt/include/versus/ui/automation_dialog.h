#pragma once

class QWidget;
namespace versus::control {
class LocalControlServer;
struct LocalControlServerConfig;
}

namespace versus::ui {
bool automationOnStartup();
void showAutomationDialog(QWidget *parent, control::LocalControlServer &server,
                          const control::LocalControlServerConfig &config, bool allowStartup);
}
