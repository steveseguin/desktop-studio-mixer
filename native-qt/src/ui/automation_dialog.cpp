#include "versus/ui/automation_dialog.h"
#include "versus/control/local_control_server.h"
#include "versus/ui/studio_preferences.h"

#include <QApplication>
#include <QCheckBox>
#include <QClipboard>
#include <QDialog>
#include <QDir>
#include <QFileInfo>
#include <QJsonDocument>
#include <QLabel>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QSettings>
#include <QTabWidget>
#include <QVBoxLayout>

namespace versus::ui {
namespace {
constexpr auto startupKey = "automation/enableOnStartup";
}

bool automationOnStartup() {
    return QSettings(QSettings::defaultFormat(), QSettings::UserScope, "VDO.Ninja", "Video Mixer")
        .value(startupKey, false).toBool();
}

void showAutomationDialog(QWidget *parent, control::LocalControlServer &server,
                          const control::LocalControlServerConfig &config, bool allowStartup) {
    QDialog dialog(parent);
    dialog.setWindowTitle(studioText("Local AI / MCP"));
    dialog.setObjectName("automationSetup");
    dialog.resize(570, 470);
    auto *layout = new QVBoxLayout(&dialog);
    layout->setContentsMargins(20, 18, 20, 16);
    layout->setSpacing(10);
    const auto label = [&](const QString &text) {
        auto *item = new QLabel(text, &dialog);
        item->setWordWrap(true);
        item->setTextFormat(Qt::PlainText);
        layout->addWidget(item);
        return item;
    };
    label(studioText("Connect an AI assistant"))->setStyleSheet("font-size:19px;font-weight:600");
    label(studioText("Enable control for this window, then paste the setup into a trusted MCP client. "
                     "It can see Studio, change your show, record, go live and quit the app."));
    auto *row = new QHBoxLayout;
    auto *status = new QLabel(&dialog);
    status->setObjectName("automationStatus");
    auto *toggle = new QPushButton(&dialog);
    toggle->setObjectName("automationToggle");
    row->addWidget(status, 1);
    row->addWidget(toggle);
    layout->addLayout(row);
    if (allowStartup) {
        auto *startup = new QCheckBox(studioText("Enable local control when Studio opens"), &dialog);
        startup->setObjectName("automationStartup");
        startup->setChecked(automationOnStartup());
        QObject::connect(startup, &QCheckBox::toggled, &dialog, [](bool enabled) {
            QSettings(QSettings::defaultFormat(), QSettings::UserScope, "VDO.Ninja", "Video Mixer")
                .setValue(startupKey, enabled);
        });
        layout->addWidget(startup);
    }
    // The client reads discovery locally. Neither clipboard format embeds a token.
    const auto program = QCoreApplication::applicationFilePath();
    const auto discovery = QFileInfo(config.discoveryPath.isEmpty()
        ? control::LocalControlServer::defaultDiscoveryPath() : config.discoveryPath).absoluteFilePath();
    const QJsonArray args{"--studio-mcp", "--discovery", discovery};
    const auto commandArray = QJsonDocument(QJsonArray{program}).toJson(QJsonDocument::Compact);
    const auto command = commandArray.mid(1, commandArray.size()-2);
    const auto arguments = QJsonDocument(args).toJson(QJsonDocument::Compact);
    const auto json = "{\n  \"mcpServers\": {\n    \"desktop-studio\": {\n      \"command\": " + command
                    + ",\n      \"args\": " + arguments + "\n    }\n  }\n}";
    const auto toml = "[mcp_servers.desktop-studio]\ncommand = " + command + "\nargs = " + arguments;
    auto *tabs = new QTabWidget(&dialog);
    tabs->setObjectName("automationConfig");
    for (const auto &data : {json, toml}) {
        auto *preview = new QPlainTextEdit(QString::fromUtf8(data), tabs);
        preview->setReadOnly(true);
        preview->setAccessibleName(studioText("MCP setup"));
        preview->setTabChangesFocus(true);
        tabs->addTab(preview, data == json ? studioText("MCP JSON") : studioText("Codex TOML"));
    }
    layout->addWidget(tabs, 1);
    auto *feedback = label(studioText("This computer only. The setup contains no access token."));
    feedback->setObjectName("automationFeedback");
    auto *buttons = new QHBoxLayout;
    auto *copy = new QPushButton(studioText("Copy setup"), &dialog);
    copy->setObjectName("automationCopy");
    auto *close = new QPushButton(studioText("Done"), &dialog);
    close->setObjectName("automationDone");
    buttons->addStretch();
    buttons->addWidget(copy);
    buttons->addWidget(close);
    layout->addLayout(buttons);
    const auto refresh = [&] {
        const bool active = server.isRunning();
        status->setText(active ? studioText("Local control is on") : studioText("Local control is off"));
        toggle->setText(active ? studioText("Stop local control") : studioText("Enable local control"));
        toggle->setAccessibleName(toggle->text());
        status->setAccessibleName(status->text());
        if (active && !server.hasDiscoveryFile())
            feedback->setText(studioText("Cannot write the connection file. Check the folder and restart local control."));
    };
    QObject::connect(toggle, &QPushButton::clicked, &dialog, [&] {
        if (server.isRunning()) {
            server.stop();
            feedback->setText(studioText("Disconnected. Your show and outputs keep running."));
        } else if (server.start(config)) {
            feedback->setText(studioText("Ready. Ask your assistant to check Studio status."));
        } else {
            feedback->setText(studioText("Could not start local control. Check the port and try again."));
        }
        refresh();
    });
    QObject::connect(copy, &QPushButton::clicked, &dialog, [&] {
        const auto *editor = qobject_cast<QPlainTextEdit *>(tabs->currentWidget());
        QApplication::clipboard()->setText(editor->toPlainText());
        feedback->setText(studioText("Setup copied. Paste it into your MCP client."));
    });
    QObject::connect(close, &QPushButton::clicked, &dialog, &QDialog::accept);
    refresh();
    dialog.exec();
}
}
