/* This file is part of Clementine.
   Copyright 2026, John Maguire <john.maguire@gmail.com>

   Clementine is free software: you can redistribute it and/or modify
   it under the terms of the GNU General Public License as published by
   the Free Software Foundation, either version 3 of the License, or
   (at your option) any later version.

   Clementine is distributed in the hope that it will be useful,
   but WITHOUT ANY WARRANTY; without even the implied warranty of
   MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
   GNU General Public License for more details.

   You should have received a copy of the GNU General Public License
   along with Clementine.  If not, see <http://www.gnu.org/licenses/>.
*/

#include "remoteclementinesettingspage.h"

#include <QFont>
#include <QHostAddress>
#include <QIcon>
#include <QKeyEvent>
#include <QPalette>
#include <QStringList>

#include "internet/core/internetmodel.h"
#include "networkremote/networkremote.h"
#include "networkremote/pairing/remotekeys.h"
#include "ui/iconloader.h"
#include "ui_remoteclementinesettingspage.h"

namespace {

const char* kErrorStyle = "QLabel { color: #d9534f; }";
const char* kManualSentinel = "__manual__";

void ApplyMutedStyle(QLabel* label) {
  QPalette pal = label->palette();
  pal.setColor(QPalette::WindowText,
               pal.color(QPalette::Disabled, QPalette::WindowText));
  label->setPalette(pal);
}

void ClearLabelStyle(QLabel* label) {
  label->setStyleSheet(QString());
  label->setPalette(QPalette());
}

bool LooksLikePairingLink(const QString& trimmed) {
  return trimmed.contains("://") ||
         trimmed.startsWith("clementine-remote:", Qt::CaseInsensitive) ||
         trimmed.contains("secret=", Qt::CaseInsensitive);
}

// Splits |typed| into ASCII-lowercased words using the exact same word-boundary
// rules as remotekeys::CanonicalPairingCode().
QStringList SplitPairingWords(const QString& typed) {
  QStringList words;
  QString current;
  for (const QChar c : typed) {
    const ushort code = c.unicode();
    if (code >= 'A' && code <= 'Z') {
      current.append(QChar(code - 'A' + 'a'));
    } else if (code >= 'a' && code <= 'z') {
      current.append(c);
    } else if (!current.isEmpty()) {
      words.append(current);
      current.clear();
    }
  }
  if (!current.isEmpty()) {
    words.append(current);
  }
  return words;
}

// Per docs/remote-protocol.md ("Rules for clients"): a host is considered
// local/private if it is on a private, link-local, or Tailscale network, or a
// .local / localhost name.
bool IsLocalOrPrivateHost(const QString& host) {
  const QString trimmed = host.trimmed();
  if (trimmed.isEmpty()) return false;
  if (trimmed.compare("localhost", Qt::CaseInsensitive) == 0 ||
      trimmed.endsWith(".local", Qt::CaseInsensitive)) {
    return true;
  }
  QHostAddress addr(trimmed);
  if (addr.isNull()) {
    return false;
  }
  return NetworkRemote::LocalClientsCanReach(addr);
}

}  // namespace

RemoteClementineSettingsPage::RemoteClementineSettingsPage(
    SettingsDialog* dialog)
    : SettingsPage(dialog),
      ui_(new Ui_RemoteClementineSettingsPage),
      service_(InternetModel::Service<RemoteClementineService>()),
      input_is_link_(false),
      parsed_link_valid_(false),
      link_has_non_local_host_(false),
      user_chose_manual_(false) {
  ui_->setupUi(this);
  setWindowIcon(QIcon(":/icon.png"));

  for (const QString& word : remotekeys::PairingWords()) {
    valid_words_.insert(word);
  }

  ui_->status_banner_icon->setPixmap(
      IconLoader::Load("dialog-warning", IconLoader::Base).pixmap(22));
  ui_->refresh_catalogue->setIcon(
      IconLoader::Load("view-refresh", IconLoader::Base));
  ui_->unpair->setIcon(IconLoader::Load("list-remove", IconLoader::Base));

  QFont bold_font = ui_->server_name_value->font();
  bold_font.setBold(true);
  ui_->server_name_value->setFont(bold_font);

  ApplyMutedStyle(ui_->help_note);

  ui_->port->setValue(RemoteClementineService::kDefaultPort);
  ui_->status_banner->hide();
  ui_->validation_label->hide();
  ui_->non_local_warning_container->hide();
  ui_->pair_status_label->clear();

  ui_->host->installEventFilter(this);
  ui_->pairing_input->installEventFilter(this);

  connect(ui_->unpair, &QPushButton::clicked, this,
          &RemoteClementineSettingsPage::Unpair);
  connect(ui_->refresh_catalogue, &QPushButton::clicked, this,
          &RemoteClementineSettingsPage::RefreshCatalogue);

  connect(ui_->discovered_servers,
          qOverload<int>(&QComboBox::currentIndexChanged), this,
          &RemoteClementineSettingsPage::OnServerSelectionChanged);
  connect(ui_->host, &QLineEdit::textChanged, this,
          &RemoteClementineSettingsPage::UpdateActionButtons);
  connect(ui_->pairing_input, &QLineEdit::textChanged, this,
          &RemoteClementineSettingsPage::OnPairingInputEdited);
  connect(ui_->confirm_non_local_host, &QCheckBox::toggled, this,
          &RemoteClementineSettingsPage::OnConfirmNonLocalToggled);
  connect(ui_->pair_button, &QPushButton::clicked, this,
          &RemoteClementineSettingsPage::StartPairing);

  connect(service_, &RemoteClementineService::LoginStateChanged, this,
          &RemoteClementineSettingsPage::OnLoginStateChanged);
  connect(service_, &RemoteClementineService::PairingSucceeded, this,
          &RemoteClementineSettingsPage::OnPairingSucceeded);
  connect(service_, &RemoteClementineService::PairingFailed, this,
          &RemoteClementineSettingsPage::OnPairingFailed);
  connect(service_, &RemoteClementineService::CredentialsChanged, this,
          &RemoteClementineSettingsPage::OnCredentialsChanged);
  connect(service_, &RemoteClementineService::SyncStateChanged, this,
          &RemoteClementineSettingsPage::OnSyncStateChanged);

  if (service_->discovery()) {
    connect(service_->discovery(), &RemoteClementineDiscovery::ServersChanged,
            this, &RemoteClementineSettingsPage::OnDiscoveredServersChanged);
  }
}

RemoteClementineSettingsPage::~RemoteClementineSettingsPage() { delete ui_; }

void RemoteClementineSettingsPage::Load() {
  if (service_->discovery()) {
    UpdateDiscoveredServers(service_->discovery()->Servers());
  } else {
    UpdateDiscoveredServers(QList<DiscoveredClementine>());
  }

  UpdatePairingInputValidation();
  UpdatePairedUi();
  OnLoginStateChanged(service_->login_state());
}

void RemoteClementineSettingsPage::Save() {
  // Pairing and unpairing act directly on RemoteClementineService and persist
  // immediately without waiting for OK/Apply.
}

bool RemoteClementineSettingsPage::eventFilter(QObject* object, QEvent* event) {
  if ((object == ui_->pairing_input || object == ui_->host) &&
      event->type() == QEvent::KeyPress) {
    const QKeyEvent* key_event = static_cast<QKeyEvent*>(event);
    if (key_event->key() == Qt::Key_Return ||
        key_event->key() == Qt::Key_Enter) {
      StartPairing();
      return true;
    }
  }
  return SettingsPage::eventFilter(object, event);
}

void RemoteClementineSettingsPage::OnDiscoveredServersChanged(
    const QList<DiscoveredClementine>& servers) {
  UpdateDiscoveredServers(servers);
}

void RemoteClementineSettingsPage::OnServerSelectionChanged(int /*index*/) {
  user_chose_manual_ =
      !discovered_servers_.isEmpty() &&
      ui_->discovered_servers->currentData().toString() == kManualSentinel;
  UpdateServerFieldsVisibility();
  UpdateActionButtons();
}

void RemoteClementineSettingsPage::OnPairingInputEdited() {
  UpdatePairingInputValidation();
}

void RemoteClementineSettingsPage::OnConfirmNonLocalToggled() {
  UpdateActionButtons();
}

void RemoteClementineSettingsPage::StartPairing() {
  if (!ui_->pair_button->isEnabled()) return;

  if (input_is_link_) {
    if (!parsed_link_valid_ || parsed_link_.hosts.isEmpty()) return;
    ClearLabelStyle(ui_->pair_status_label);
    ApplyMutedStyle(ui_->pair_status_label);
    ui_->pair_status_label->setText(
        tr("Pairing with %1...").arg(parsed_link_.hosts.first()));
    ui_->pair_status_label->show();
    service_->PairWithLink(parsed_link_);
  } else {
    const QString host = SelectedHost();
    const quint16 port = SelectedPort();
    if (host.isEmpty() || port == 0 || canonical_code_.isEmpty()) return;
    ClearLabelStyle(ui_->pair_status_label);
    ApplyMutedStyle(ui_->pair_status_label);
    ui_->pair_status_label->setText(tr("Pairing with %1...").arg(host));
    ui_->pair_status_label->show();
    service_->PairWithWords(host, port, SelectedServerName(), canonical_code_);
  }

  UpdatePairedUi();
  UpdateActionButtons();
}

void RemoteClementineSettingsPage::Unpair() {
  ui_->pairing_input->clear();
  ui_->pair_status_label->clear();
  service_->Unpair();
}

void RemoteClementineSettingsPage::RefreshCatalogue() {
  service_->RefreshCatalogue();
}

void RemoteClementineSettingsPage::OnLoginStateChanged(
    RemoteClementineService::LoginState state) {
  UpdatePairedUi();

  QString banner;
  QString status_text;
  QPixmap status_icon;
  switch (state) {
    case RemoteClementineService::LoginState_Connected:
      status_text = tr("Connected");
      status_icon =
          IconLoader::Load("dialog-ok-apply", IconLoader::Base).pixmap(16);
      break;
    case RemoteClementineService::LoginState_Connecting:
      status_text = tr("Connecting...");
      break;
    case RemoteClementineService::LoginState_SyncUnavailable:
      status_text = tr("Connected (streaming unavailable)");
      status_icon =
          IconLoader::Load("dialog-warning", IconLoader::Base).pixmap(16);
      banner =
          tr("Connected to %1, but media sync or downloads are disabled on the "
             "remote Clementine. Enable \"Allow downloads\" and start it with "
             "--media-sync to stream tracks.")
              .arg(service_->server_name());
      break;
    case RemoteClementineService::LoginState_ServerUnreachable:
      status_text = tr("Unreachable");
      status_icon =
          IconLoader::Load("dialog-warning", IconLoader::Base).pixmap(16);
      banner = tr("Couldn't reach %1. Check that the remote Clementine is "
                  "running and reachable on the network.")
                   .arg(service_->server_name());
      break;
    case RemoteClementineService::LoginState_AuthFailed:
      status_text = tr("Authentication failed");
      status_icon =
          IconLoader::Load("dialog-warning", IconLoader::Base).pixmap(16);
      banner = tr("%1 didn't accept this computer's pairing key. Make sure "
                  "this is the Clementine you paired with, or unpair and pair "
                  "again.")
                   .arg(service_->server_name());
      break;
    case RemoteClementineService::LoginState_DeviceForgotten:
      status_text = tr("Removed by server");
      banner =
          tr("This computer was removed from the remote Clementine's paired "
             "devices. Pair again to reconnect.");
      break;
    case RemoteClementineService::LoginState_NotConfigured:
      break;
  }

  ui_->server_status_icon->setPixmap(status_icon);
  ui_->server_status_icon->setVisible(!status_icon.isNull());
  ui_->server_status_value->setText(status_text);
  ui_->status_banner_label->setText(banner);
  ui_->status_banner->setVisible(!banner.isEmpty());
  UpdateActionButtons();
}

void RemoteClementineSettingsPage::OnPairingSucceeded() {
  ui_->pairing_input->clear();
  ui_->pair_status_label->clear();
  UpdatePairedUi();
  UpdateActionButtons();
}

void RemoteClementineSettingsPage::OnPairingFailed(const QString& message) {
  ClearLabelStyle(ui_->pair_status_label);
  ui_->pair_status_label->setStyleSheet(kErrorStyle);
  ui_->pair_status_label->setText(tr("Pairing failed: %1").arg(message));
  ui_->pair_status_label->show();
  UpdatePairedUi();
  UpdateActionButtons();
}

void RemoteClementineSettingsPage::OnCredentialsChanged() {
  UpdatePairedUi();
  UpdateActionButtons();
}

void RemoteClementineSettingsPage::OnSyncStateChanged(bool /*syncing*/) {
  UpdateActionButtons();
}

void RemoteClementineSettingsPage::UpdateDiscoveredServers(
    const QList<DiscoveredClementine>& servers) {
  const QString previous_key =
      ui_->discovered_servers->currentData().toString();
  const bool had_items = ui_->discovered_servers->count() > 0;

  discovered_servers_ = servers;

  ui_->discovered_servers->blockSignals(true);
  ui_->discovered_servers->clear();

  int restore_index = -1;
  for (int i = 0; i < discovered_servers_.size(); ++i) {
    const DiscoveredClementine& server = discovered_servers_[i];
    const QString display_name =
        server.name.isEmpty() ? server.host : server.name;
    const QString label = QString("%1 (%2:%3)")
                              .arg(display_name)
                              .arg(server.host)
                              .arg(server.port);
    ui_->discovered_servers->addItem(label, server.service_key);
    if (had_items && server.service_key == previous_key) {
      restore_index = i;
    }
  }

  const int manual_index = ui_->discovered_servers->count();
  ui_->discovered_servers->addItem(tr("Enter address manually..."),
                                   QString::fromLatin1(kManualSentinel));

  if (restore_index >= 0) {
    ui_->discovered_servers->setCurrentIndex(restore_index);
  } else if (user_chose_manual_ ||
             (had_items && previous_key != kManualSentinel &&
              !previous_key.isEmpty()) ||
             (had_items && previous_key == kManualSentinel &&
              !ui_->host->text().trimmed().isEmpty())) {
    ui_->discovered_servers->setCurrentIndex(manual_index);
  } else if (!discovered_servers_.isEmpty()) {
    ui_->discovered_servers->setCurrentIndex(0);
  } else {
    ui_->discovered_servers->setCurrentIndex(manual_index);
  }
  ui_->discovered_servers->blockSignals(false);

  UpdateServerFieldsVisibility();
  UpdateActionButtons();
}

void RemoteClementineSettingsPage::UpdateServerFieldsVisibility() {
  const bool show_server_picker = !input_is_link_;
  const bool show_manual_address = !input_is_link_ && IsManualServerSelected();

  ui_->discovered_servers_label->setVisible(show_server_picker);
  ui_->discovered_servers->setVisible(show_server_picker);
  ui_->host_label->setVisible(show_manual_address);
  ui_->manual_host_container->setVisible(show_manual_address);
}

void RemoteClementineSettingsPage::UpdatePairingInputValidation() {
  const QString raw = ui_->pairing_input->text();
  const QString trimmed = raw.trimmed();

  canonical_code_.clear();
  parsed_link_ = pairinglink::ParsedLink();
  parsed_link_valid_ = false;
  link_has_non_local_host_ = false;
  input_is_link_ = LooksLikePairingLink(trimmed);

  UpdateServerFieldsVisibility();

  if (trimmed.isEmpty()) {
    last_non_local_hosts_.clear();
    ui_->validation_label->hide();
    ui_->non_local_warning_container->hide();
    ui_->confirm_non_local_host->setChecked(false);
    UpdateActionButtons();
    return;
  }

  if (input_is_link_) {
    if (!pairinglink::ParseLink(trimmed, &parsed_link_)) {
      last_non_local_hosts_.clear();
      ClearLabelStyle(ui_->validation_label);
      ui_->validation_label->setStyleSheet(kErrorStyle);
      ui_->validation_label->setText(
          tr("Not a valid Clementine pairing link."));
      ui_->validation_label->show();
      ui_->non_local_warning_container->hide();
      ui_->confirm_non_local_host->setChecked(false);
      UpdateActionButtons();
      return;
    }

    parsed_link_valid_ = true;
    ClearLabelStyle(ui_->validation_label);
    ApplyMutedStyle(ui_->validation_label);
    ui_->validation_label->setText(tr("Address: %1 (port %2)")
                                       .arg(parsed_link_.hosts.join(", "))
                                       .arg(parsed_link_.port));
    ui_->validation_label->show();

    QStringList non_local_hosts;
    for (const QString& host : parsed_link_.hosts) {
      if (!IsLocalOrPrivateHost(host)) {
        non_local_hosts.append(host);
      }
    }

    link_has_non_local_host_ = !non_local_hosts.isEmpty();
    if (link_has_non_local_host_) {
      if (non_local_hosts != last_non_local_hosts_) {
        ui_->confirm_non_local_host->setChecked(false);
        last_non_local_hosts_ = non_local_hosts;
      }
      ClearLabelStyle(ui_->link_warning_label);
      ui_->link_warning_label->setStyleSheet(kErrorStyle);
      ui_->link_warning_label->setText(
          tr("Warning: %1 is not on a private, local, or Tailscale network. "
             "Only pair if you expect this Clementine to be reachable over the "
             "public internet.")
              .arg(non_local_hosts.join(", ")));
      ui_->non_local_warning_container->show();
    } else {
      last_non_local_hosts_.clear();
      ui_->non_local_warning_container->hide();
      ui_->confirm_non_local_host->setChecked(false);
    }

    UpdateActionButtons();
    return;
  }

  // Eight-word pairing code mode.
  last_non_local_hosts_.clear();
  ui_->non_local_warning_container->hide();
  ui_->confirm_non_local_host->setChecked(false);
  canonical_code_ = remotekeys::CanonicalPairingCode(raw);

  const QStringList words = SplitPairingWords(raw);
  QStringList unknown;
  for (const QString& word : words) {
    if (!valid_words_.contains(word) && !unknown.contains(word)) {
      unknown.append(word);
    }
  }

  ClearLabelStyle(ui_->validation_label);
  if (!unknown.isEmpty()) {
    ui_->validation_label->setStyleSheet(kErrorStyle);
    if (unknown.size() == 1) {
      ui_->validation_label->setText(
          tr("Unknown pairing word: \"%1\"").arg(unknown.first()));
    } else {
      ui_->validation_label->setText(
          tr("Unknown pairing words: %1").arg(unknown.join(", ")));
    }
  } else if (canonical_code_.isEmpty()) {
    if (words.size() < remotekeys::kPairingCodeWords) {
      ApplyMutedStyle(ui_->validation_label);
      ui_->validation_label->setText(tr("%1 of %2 words entered.")
                                         .arg(words.size())
                                         .arg(remotekeys::kPairingCodeWords));
    } else {
      ui_->validation_label->setStyleSheet(kErrorStyle);
      ui_->validation_label->setText(
          tr("Pairing codes have exactly %1 words (%2 entered).")
              .arg(remotekeys::kPairingCodeWords)
              .arg(words.size()));
    }
  } else {
    ApplyMutedStyle(ui_->validation_label);
    ui_->validation_label->setText(tr("Pairing code looks valid."));
  }
  ui_->validation_label->show();

  UpdateActionButtons();
}

void RemoteClementineSettingsPage::UpdatePairedUi() {
  const bool paired = service_->is_paired();
  const bool pairing = service_->is_pairing();

  ui_->server_group->setVisible(paired);
  ui_->pair_group->setVisible(!paired);
  ui_->pair_group->setEnabled(!pairing);
  ui_->help_note->setVisible(!paired);

  if (paired) {
    const RemoteClementineCredentials& creds = service_->credentials();
    ui_->server_name_value->setText(service_->server_name());
    ui_->server_address_value->setText(
        QString("%1:%2").arg(creds.host).arg(creds.port));
  }
}

void RemoteClementineSettingsPage::UpdateActionButtons() {
  const bool busy = service_->is_pairing();
  bool can_pair = false;
  if (!busy) {
    if (input_is_link_) {
      can_pair =
          parsed_link_valid_ && (!link_has_non_local_host_ ||
                                 ui_->confirm_non_local_host->isChecked());
    } else {
      can_pair = !SelectedHost().isEmpty() && !canonical_code_.isEmpty();
    }
  }

  ui_->pair_button->setEnabled(can_pair);
  ui_->pair_button->setText(busy ? tr("Pairing...") : tr("Pair"));

  const bool connected =
      service_->login_state() ==
          RemoteClementineService::LoginState_Connected ||
      service_->login_state() ==
          RemoteClementineService::LoginState_SyncUnavailable;
  ui_->refresh_catalogue->setEnabled(connected && !service_->is_syncing());
  ui_->refresh_catalogue->setText(service_->is_syncing()
                                      ? tr("Refreshing catalogue...")
                                      : tr("Refresh catalogue"));
  ui_->unpair->setEnabled(service_->is_paired() && !busy);
}

bool RemoteClementineSettingsPage::IsManualServerSelected() const {
  if (discovered_servers_.isEmpty()) return true;
  const int index = ui_->discovered_servers->currentIndex();
  if (index < 0 || index >= discovered_servers_.size()) return true;
  return ui_->discovered_servers->currentData().toString() == kManualSentinel;
}

QString RemoteClementineSettingsPage::SelectedHost() const {
  if (IsManualServerSelected()) {
    return ui_->host->text().trimmed();
  }
  const int index = ui_->discovered_servers->currentIndex();
  if (index >= 0 && index < discovered_servers_.size()) {
    return discovered_servers_[index].host;
  }
  return QString();
}

quint16 RemoteClementineSettingsPage::SelectedPort() const {
  if (IsManualServerSelected()) {
    return static_cast<quint16>(ui_->port->value());
  }
  const int index = ui_->discovered_servers->currentIndex();
  if (index >= 0 && index < discovered_servers_.size()) {
    return discovered_servers_[index].port;
  }
  return RemoteClementineService::kDefaultPort;
}

QString RemoteClementineSettingsPage::SelectedServerName() const {
  if (IsManualServerSelected()) {
    return QString();
  }
  const int index = ui_->discovered_servers->currentIndex();
  if (index >= 0 && index < discovered_servers_.size()) {
    return discovered_servers_[index].name;
  }
  return QString();
}
