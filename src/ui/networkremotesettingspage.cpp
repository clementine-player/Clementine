/* This file is part of Clementine.
   Copyright 2010, David Sansome <me@davidsansome.com>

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

#include "networkremotesettingspage.h"

#include <QApplication>
#include <QClipboard>
#include <QDesktopServices>
#include <QDir>
#include <QFile>
#include <QHostInfo>
#include <QInputDialog>
#include <QLocale>
#include <QMessageBox>
#include <QNetworkInterface>
#include <QSettings>
#include <QStyle>
#include <QTimer>
#include <QUrl>
#include <algorithm>

#if (QT_VERSION >= QT_VERSION_CHECK(5, 10, 0))
#include <QRandomGenerator>
#endif

#include "core/application.h"
#include "core/utilities.h"
#include "networkremote/networkremote.h"
#include "networkremote/networkremotehelper.h"
#include "networkremote/pairing/pairinglink.h"
#include "networkremote/pairing/remotepairing.h"
#include "networkremote/pairing/remotetls.h"
#include "remotecontrolmessages.pb.h"
#include "transcoder/transcoder.h"
#include "transcoder/transcoderoptionsdialog.h"
#include "ui/iconloader.h"
#include "ui/settingsdialog.h"
#include "ui_networkremotesettingspage.h"

const char* NetworkRemoteSettingsPage::kPlayStoreUrl =
    "https://play.google.com/store/apps/"
    "details?id=org.clementine_player.remote";

static bool ComparePresetsByName(const TranscoderPreset& left,
                                 const TranscoderPreset& right) {
  return left.name_ < right.name_;
}

NetworkRemoteSettingsPage::NetworkRemoteSettingsPage(SettingsDialog* dialog)
    : SettingsPage(dialog),
      ui_(new Ui_NetworkRemoteSettingsPage),
      pairing_timer_(new QTimer(this)) {
  ui_->setupUi(this);
  setWindowIcon(IconLoader::Load("ipodtouchicon", IconLoader::Base));

  // Set here rather than in the .ui file, which can't give translators notes.
  ui_->cast_note->setText(
      // TRANSLATORS: On the Network Remote settings page, under "Use a
      // network remote control". Chromecasts, and other devices Clementine
      // can play on, download the audio from Clementine through the network
      // remote, so they only work while it's on, listening on an address in
      // the device's network.
      tr("Chromecasts and other devices you play on get their music from "
         "Clementine through the network remote, so they need it turned on, "
         "and listening on an address in their network."));
  ui_->allow_streaming->setToolTip(
      // TRANSLATORS: The tooltip of "Allow playing on remote devices". It's
      // for phones running the Clementine Remote app, which can act as the
      // speaker and choose where Clementine plays; Chromecasts don't need it.
      tr("Let a phone or tablet running Clementine Remote act as the speaker, "
         "and choose where Clementine plays: Clementine keeps the playlist and "
         "streams the audio to the device."));

  connect(ui_->options, SIGNAL(clicked()), SLOT(Options()));
  connect(ui_->listen_on_all_addresses, &QCheckBox::toggled, this,
          [this](bool all) {
            ui_->listen_networks->setEnabled(!all);
            ui_->add_network->setEnabled(!all);
            UpdateRemoveButton();
          });
  connect(ui_->add_network, SIGNAL(clicked()), SLOT(AddNetwork()));
  connect(ui_->remove_network, SIGNAL(clicked()), SLOT(RemoveNetwork()));
  connect(ui_->listen_networks, &QListWidget::currentItemChanged, this,
          &NetworkRemoteSettingsPage::UpdateRemoveButton);

  // As the About action.
  const int info_size = style()->pixelMetric(QStyle::PM_SmallIconSize);
  ui_->all_addresses_info->setPixmap(
      IconLoader::Load("help-about", IconLoader::Base)
          .pixmap(info_size, info_size));

  ui_->listen_warning->hide();
  connect(ui_->only_non_public_ip, &QCheckBox::toggled, this,
          &NetworkRemoteSettingsPage::UpdateListenWarning);
  connect(ui_->listen_on_all_addresses, &QCheckBox::toggled, this,
          &NetworkRemoteSettingsPage::UpdateListenWarning);
  connect(ui_->listen_networks, &QListWidget::itemChanged, this,
          &NetworkRemoteSettingsPage::UpdateListenWarning);

  ui_->play_store->installEventFilter(this);

  // Pairing, behind --remote-encryption while it's being built.
  const bool pairing_offered =
      NetworkRemote::EncryptionEnabled() && remotetls::Available();
  ui_->pairing_container->setVisible(pairing_offered);
  ui_->pairing_container->setEnabled(false);
  connect(ui_->use_remote, &QCheckBox::toggled, ui_->pairing_container,
          &QWidget::setEnabled);
  ui_->pairing_help->setText(
      // TRANSLATORS: On the Network Remote settings page, beside a QR code and
      // eight words. Clementine Remote is the app on the phone or tablet. The
      // words are the pairing code, which works once, for 10 minutes.
      tr("Scan this code with the device's camera, or type these words in "
         "Clementine Remote."));
  QFont code_font = ui_->pairing_code->font();
  code_font.setPointSizeF(code_font.pointSizeF() * 1.4);
  ui_->pairing_code->setFont(code_font);
  // TRANSLATORS: A button beside the pairing code, which replaces it with a
  // new one.
  ui_->new_pairing_code->setText(tr("New code"));
  // TRANSLATORS: A button beside the pairing code, which copies its words, so
  // they can be pasted into Clementine Remote.
  ui_->copy_pairing_code->setText(tr("Copy code"));
  ui_->copy_pairing_code->setIcon(
      IconLoader::Load("edit-copy", IconLoader::Base));
  // TRANSLATORS: A button beside the pairing code, which copies the
  // clementine-remote://pair link (the same link held in the QR code), so it
  // can be pasted into another Clementine instance.
  ui_->copy_pairing_link->setText(tr("Copy link"));
  ui_->copy_pairing_link->setIcon(
      IconLoader::Load("edit-copy", IconLoader::Base));
  // TRANSLATORS: A button under the list of paired devices, which removes the
  // selected one. It has to pair again to connect.
  ui_->forget_phone->setText(tr("Forget"));
  ui_->only_paired_remotes->setText(
      // TRANSLATORS: A setting on the Network Remote settings page.
      tr("Only allow paired devices"));
  ui_->only_paired_remotes->setToolTip(
      // TRANSLATORS: The tooltip of "Only allow paired devices".
      tr("Devices that haven't paired, and older versions of Clementine "
         "Remote, are refused while this is on."));
  // Pairing replaces the auth code, so it's no longer offered. One that was
  // set before keeps working for devices that haven't paired.
  ui_->use_auth_code->setVisible(!pairing_offered);
  ui_->auth_code->setVisible(!pairing_offered);
  connect(ui_->new_pairing_code, SIGNAL(clicked()), SLOT(NewPairingCode()));
  connect(ui_->copy_pairing_code, SIGNAL(clicked()), SLOT(CopyPairingCode()));
  connect(ui_->copy_pairing_link, SIGNAL(clicked()), SLOT(CopyPairingLink()));
  connect(ui_->forget_phone, SIGNAL(clicked()), SLOT(ForgetPhone()));
  connect(ui_->paired_phones, &QListWidget::currentItemChanged, this,
          [this](QListWidgetItem* current) {
            ui_->forget_phone->setEnabled(current != nullptr);
          });
  pairing_timer_->setInterval(1000);
  connect(pairing_timer_, &QTimer::timeout, this,
          &NetworkRemoteSettingsPage::UpdatePairing);

  // Get presets
  QList<TranscoderPreset> presets = Transcoder::GetAllPresets();
  std::sort(presets.begin(), presets.end(), ComparePresetsByName);
  for (const TranscoderPreset& preset : presets) {
    ui_->format->addItem(
        QString("%1 (.%2)").arg(preset.name_, preset.extension_),
        QVariant::fromValue(preset));
  }
}

NetworkRemoteSettingsPage::~NetworkRemoteSettingsPage() { delete ui_; }

bool NetworkRemoteSettingsPage::eventFilter(QObject* object, QEvent* event) {
  if (object == ui_->play_store &&
      event->type() == QEvent::MouseButtonRelease) {
    QDesktopServices::openUrl(QUrl(kPlayStoreUrl));
    return true;
  }

  return SettingsPage::eventFilter(object, event);
}

void NetworkRemoteSettingsPage::Load() {
  QSettings s;

  s.beginGroup(NetworkRemote::kSettingsGroup);

  ui_->use_remote->setChecked(s.value("use_remote").toBool());
  ui_->remote_port->setValue(
      s.value("port", NetworkRemote::kDefaultServerPort).toInt());
  ui_->only_non_public_ip->setChecked(
      s.value("only_non_public_ip", true).toBool());

  ui_->listen_on_all_addresses->setChecked(
      s.value("listen_on_all_addresses", true).toBool());
  const bool all = ui_->listen_on_all_addresses->isChecked();
  ui_->listen_networks->setEnabled(!all);
  ui_->add_network->setEnabled(!all);
  PopulateListenNetworks(s.contains("listen_networks")
                             ? s.value("listen_networks").toStringList()
                             : NetworkRemote::NetworksOfAddresses(
                                   s.value("listen_addresses").toStringList(),
                                   NetworkRemote::PresentAddresses()));
  UpdateListenWarning();
  UpdateRemoveButton();

  // Auth Code, 5 digits
  ui_->use_auth_code->setChecked(s.value("use_auth_code", false).toBool());
#if (QT_VERSION < QT_VERSION_CHECK(5, 10, 0))
  ui_->auth_code->setValue(s.value("auth_code", qrand() % 100000).toInt());
#else
  ui_->auth_code->setValue(
      s.value("auth_code", QRandomGenerator::global()->bounded(100000))
          .toInt());
#endif

  // NetworkRemote saves the default: on for new installs.
  ui_->only_paired_remotes->setChecked(
      s.value("only_paired_remotes", !s.contains("use_remote")).toBool());
  ui_->pairing_container->setEnabled(ui_->use_remote->isChecked());

  ui_->allow_downloads->setChecked(s.value("allow_downloads", false).toBool());
  ui_->allow_streaming->setChecked(s.value("allow_streaming", false).toBool());
  ui_->convert_lossless->setChecked(
      s.value("convert_lossless", false).toBool());

  // Load settings
  QString last_output_format =
      s.value("last_output_format", "audio/x-vorbis").toString();
  for (int i = 0; i < ui_->format->count(); ++i) {
    if (last_output_format ==
        ui_->format->itemData(i).value<TranscoderPreset>().codec_mimetype_) {
      ui_->format->setCurrentIndex(i);
      break;
    }
  }

  ui_->files_root_folder->SetPath(s.value("files_root_folder", "").toString());
  ui_->files_music_extensions->setText(
      s.value("files_music_extensions",
              Application::kDefaultMusicExtensionsAllowedRemotely)
          .toStringList()
          .join(","));

  s.endGroup();

  // Get the right play store badge for this language.
  QString language = dialog()->app()->language_without_region();

  QString badge_filename = ":/playstore/" + language + "_generic_rgb_wo_45.png";
  if (!QFile::exists(badge_filename)) {
    badge_filename = ":/playstore/en_generic_rgb_wo_45.png";
  }

  ui_->play_store->setPixmap(QPixmap(badge_filename));
}

namespace {

// Whether |iface| is worth offering in the "Listen on" list: not loopback,
// connected, and not a bridge that only joins this computer's containers or
// virtual machines, such as docker0. A bridge a network card is part of, as
// when a VM host's LAN address is on br0, is kept.
bool OffersListenNetwork(const QNetworkInterface& iface) {
  const QNetworkInterface::InterfaceFlags flags = iface.flags();
  if ((flags & QNetworkInterface::IsLoopBack) ||
      !(flags & QNetworkInterface::IsRunning)) {
    return false;
  }

#ifdef Q_OS_LINUX
  const QString sys_net = "/sys/class/net/";
  const QDir ports(sys_net + iface.name() + "/brif");
  if (ports.exists()) {
    for (const QString& port :
         ports.entryList(QDir::Dirs | QDir::NoDotAndDotDot)) {
      // Only network cards have a device.
      if (QFile::exists(sys_net + port + "/device")) return true;
    }
    return false;
  }
#endif

  return true;
}

}  // namespace

void NetworkRemoteSettingsPage::PopulateListenNetworks(
    const QStringList& chosen) {
  ui_->listen_networks->clear();

  // A row for each interface, by name, with its networks and this
  // computer's addresses in them.
  QStringList present;
  QList<QHostAddress> present_addresses;
  // Every interface with an address, including ones the list leaves out.
  QStringList all_addresses;
  QList<QNetworkInterface> interfaces = QNetworkInterface::allInterfaces();
  std::sort(interfaces.begin(), interfaces.end(),
            [](const QNetworkInterface& left, const QNetworkInterface& right) {
              return QString::compare(left.humanReadableName(),
                                      right.humanReadableName(),
                                      Qt::CaseInsensitive) < 0;
            });
  for (const QNetworkInterface& iface : interfaces) {
    if (!(iface.flags() & QNetworkInterface::IsUp)) continue;

    QStringList networks;
    QStringList addresses;
    for (const QNetworkAddressEntry& entry : iface.addressEntries()) {
      // As NetworkRemote::PresentAddresses.
      if (entry.ip().protocol() == QAbstractSocket::IPv6Protocol &&
          entry.ip().isLinkLocal()) {
        continue;
      }
      const QString network =
          NetworkRemote::NetworkOf(entry.ip(), entry.prefixLength());
      if (!networks.contains(network)) networks << network;
      addresses << entry.ip().toString();
      present_addresses << entry.ip();
    }
    if (networks.isEmpty()) continue;
    present << networks;
    all_addresses << QString("%1: %2").arg(iface.humanReadableName(),
                                           addresses.join(", "));

    bool checked = false;
    for (const QString& network : networks) {
      if (chosen.contains(network)) checked = true;
    }
    // Still shown when it's chosen, so it can be unchosen, or removed.
    const bool offered = OffersListenNetwork(iface);
    if (!checked && !offered) continue;

    QListWidgetItem* item = new QListWidgetItem(
        // TRANSLATORS: A row in the Network Remote's "Listen on" list. %1 is
        // a network interface's name, such as "Wi-Fi" or "eth0", %2 its
        // networks, such as "192.168.1.0/24", separated by commas, and %3
        // this computer's addresses on them, such as "192.168.1.57",
        // separated by commas.
        tr("%1 · %2\nThis computer is %3")
            .arg(iface.humanReadableName(), networks.join(", "),
                 addresses.join(", ")),
        ui_->listen_networks);
    item->setData(Qt::UserRole, networks);
    item->setData(Qt::UserRole + 1, !offered);
    item->setFlags(item->flags() | Qt::ItemIsUserCheckable);
    item->setCheckState(checked ? Qt::Checked : Qt::Unchecked);
  }

  ui_->all_addresses_info->setToolTip(
      // TRANSLATORS: The tooltip of the information icon beside "All
      // networks" in the Network Remote's "Listen on" list. %1 is a list, one
      // per line, of this computer's network interfaces and their addresses,
      // such as "eth0: 192.168.1.57".
      tr("Listens on every address this computer has:\n%1")
          .arg(all_addresses.join("\n")));

  for (const QString& network : chosen) {
    if (present.contains(network)) continue;
    AddChosenNetwork(
        network, NetworkRemote::ListenAddresses(false, QStringList() << network,
                                                present_addresses))
        ->setCheckState(Qt::Checked);
  }
}

QListWidgetItem* NetworkRemoteSettingsPage::AddChosenNetwork(
    const QString& network, const QList<QHostAddress>& addresses) {
  QStringList texts;
  for (const QHostAddress& address : addresses) texts << address.toString();

  QListWidgetItem* item = new QListWidgetItem(
      addresses.isEmpty()
          // TRANSLATORS: A row in the Network Remote's "Listen on" list, for
          // a network this computer isn't connected to now, such as a home
          // network while it's at work. %1 is the network, such as
          // "192.168.1.0/24".
          ? tr("%1\nNot connected now. Clementine listens when this "
               "computer joins it.")
                .arg(network)
          // TRANSLATORS: A row in the Network Remote's "Listen on" list, for
          // a network that was added by hand. %1 is the network, such as
          // "192.168.1.0/24", and %2 this computer's addresses in it, such
          // as "192.168.1.57", separated by commas.
          : tr("%1\nThis computer is %2").arg(network, texts.join(", ")),
      ui_->listen_networks);
  item->setData(Qt::UserRole, QStringList() << network);
  item->setData(Qt::UserRole + 1, true);
  item->setFlags(item->flags() | Qt::ItemIsUserCheckable);
  return item;
}

void NetworkRemoteSettingsPage::AddNetwork() {
  QString label =
      // TRANSLATORS: In the dialog that adds a network, or a single
      // address, to the Network Remote's "Listen on" list.
      tr("Network or address to listen on, such as 192.168.1.0/24 or "
         "192.168.1.23:");
  QString text;
  while (true) {
    bool ok = false;
    text = QInputDialog::getText(this, tr("Add network or address"), label,
                                 QLineEdit::Normal, text, &ok);
    if (!ok) return;

    const QString network = NetworkRemote::ParseNetwork(text);
    if (!network.isEmpty()) {
      // Filled again with it chosen, so a network on an interface the list
      // leaves out, such as loopback or docker0, gets that interface's row.
      QStringList chosen;
      for (int i = 0; i < ui_->listen_networks->count(); ++i) {
        const QListWidgetItem* item = ui_->listen_networks->item(i);
        if (item->checkState() == Qt::Checked) {
          chosen << item->data(Qt::UserRole).toStringList();
        }
      }
      if (!chosen.contains(network)) chosen << network;
      PopulateListenNetworks(chosen);

      for (int i = 0; i < ui_->listen_networks->count(); ++i) {
        QListWidgetItem* item = ui_->listen_networks->item(i);
        if (item->data(Qt::UserRole).toStringList().contains(network)) {
          ui_->listen_networks->setCurrentItem(item);
        }
      }
      UpdateListenWarning();
      return;
    }

    // TRANSLATORS: Shown in the dialog that adds a network, or a single
    // address, to the Network Remote's "Listen on" list, when what was typed
    // is neither.
    label =
        tr("Enter a network like 192.168.1.0/24 or fd00::/64, or an "
           "address like 192.168.1.23.");
  }
}

void NetworkRemoteSettingsPage::RemoveNetwork() {
  QListWidgetItem* item = ui_->listen_networks->currentItem();
  if (!item || !item->data(Qt::UserRole + 1).toBool()) return;
  delete item;
  UpdateListenWarning();
  UpdateRemoveButton();
}

void NetworkRemoteSettingsPage::UpdateRemoveButton() {
  // The interfaces the list offers come back whenever the page loads, so
  // only networks added by hand, and interfaces the list leaves out, can be
  // removed.
  const QListWidgetItem* item = ui_->listen_networks->currentItem();
  ui_->remove_network->setEnabled(!ui_->listen_on_all_addresses->isChecked() &&
                                  item &&
                                  item->data(Qt::UserRole + 1).toBool());
}

void NetworkRemoteSettingsPage::UpdateListenWarning() {
  QStringList unreachable;
  if (ui_->only_non_public_ip->isChecked() &&
      !ui_->listen_on_all_addresses->isChecked()) {
    for (int i = 0; i < ui_->listen_networks->count(); ++i) {
      const QListWidgetItem* item = ui_->listen_networks->item(i);
      if (item->checkState() != Qt::Checked) continue;
      for (const QString& network : item->data(Qt::UserRole).toStringList()) {
        if (!NetworkRemote::LocalClientsCanReach(
                QHostAddress::parseSubnet(network).first)) {
          unreachable << network;
        }
      }
    }
  }

  ui_->listen_warning->setText(
      tr("Only connections from the local network are allowed, so nothing "
         "can connect through: %1")
          .arg(unreachable.join(", ")));
  ui_->listen_warning->setVisible(!unreachable.isEmpty());
}

void NetworkRemoteSettingsPage::Save() {
  QSettings s;

  s.beginGroup(NetworkRemote::kSettingsGroup);
  s.setValue("port", ui_->remote_port->value());
  s.setValue("use_remote", ui_->use_remote->isChecked());
  s.setValue("only_non_public_ip", ui_->only_non_public_ip->isChecked());
  s.setValue("listen_on_all_addresses",
             ui_->listen_on_all_addresses->isChecked());
  QStringList listen_networks;
  for (int i = 0; i < ui_->listen_networks->count(); ++i) {
    const QListWidgetItem* item = ui_->listen_networks->item(i);
    if (item->checkState() == Qt::Checked) {
      listen_networks << item->data(Qt::UserRole).toStringList();
    }
  }
  s.setValue("listen_networks", listen_networks);
  if (!ui_->use_auth_code->isHidden()) {
    s.setValue("use_auth_code", ui_->use_auth_code->isChecked());
    s.setValue("auth_code", ui_->auth_code->value());
  }
  if (ui_->pairing_container->isVisible()) {
    s.setValue("only_paired_remotes", ui_->only_paired_remotes->isChecked());
  }
  s.setValue("allow_downloads", ui_->allow_downloads->isChecked());
  s.setValue("allow_streaming", ui_->allow_streaming->isChecked());
  s.setValue("convert_lossless", ui_->convert_lossless->isChecked());

  TranscoderPreset preset = ui_->format->itemData(ui_->format->currentIndex())
                                .value<TranscoderPreset>();
  s.setValue("last_output_format", preset.codec_mimetype_);

  s.setValue("files_root_folder", ui_->files_root_folder->Path());

  QStringList files_music_extensions;
  for (const QString& extension :
       ui_->files_music_extensions->text().split(",")) {
    QString ext = extension.trimmed();
    if (ext.size() > 0 && ext.size() < 8)  // no empty string, less than 8 char
      files_music_extensions << ext;
  }
  s.setValue("files_music_extensions", files_music_extensions);

  s.endGroup();

  if (NetworkRemoteHelper::Instance()) {
    NetworkRemoteHelper::Instance()->ReloadSettings();
  }
}

void NetworkRemoteSettingsPage::Options() {
  TranscoderPreset preset = ui_->format->itemData(ui_->format->currentIndex())
                                .value<TranscoderPreset>();

  TranscoderOptionsDialog dialog(preset, this);
  dialog.set_settings_postfix(NetworkRemote::kTranscoderSettingPostfix);
  dialog.exec();
}

void NetworkRemoteSettingsPage::showEvent(QShowEvent* event) {
  SettingsPage::showEvent(event);
  if (ui_->pairing_container->isVisible()) {
    UpdatePairing();
    pairing_timer_->start();
  }
}

void NetworkRemoteSettingsPage::hideEvent(QHideEvent* event) {
  pairing_timer_->stop();
  SettingsPage::hideEvent(event);
}

RemotePairing* NetworkRemoteSettingsPage::pairing() const {
  NetworkRemote* remote = dialog()->app()->network_remote();
  return remote ? remote->pairing() : nullptr;
}

void NetworkRemoteSettingsPage::UpdatePairing() {
  RemotePairing* pairing = this->pairing();
  if (!pairing) {
    // The server isn't running, or hasn't started yet.
    shown_link_.clear();
    shown_code_.clear();
    ui_->pairing_qr->clear();
    ui_->pairing_code->setText(
        // TRANSLATORS: Shown instead of the pairing code while the network
        // remote isn't running.
        tr("Turn on the network remote control and save to pair a device."));
    ui_->pairing_hosts->clear();
    ui_->new_pairing_code->setEnabled(false);
    ui_->copy_pairing_code->setEnabled(false);
    ui_->copy_pairing_link->setEnabled(false);
    return;
  }
  ui_->new_pairing_code->setEnabled(true);
  ui_->copy_pairing_code->setEnabled(true);
  ui_->copy_pairing_link->setEnabled(true);

  // As the running server has them, which may not be what's on the page yet.
  QSettings s;
  s.beginGroup(NetworkRemote::kSettingsGroup);
  const quint16 port =
      s.value("port", NetworkRemote::kDefaultServerPort).toUInt();
  const bool all = s.value("listen_on_all_addresses", true).toBool();
  const QStringList networks = s.value("listen_networks").toStringList();
  s.endGroup();

  QList<QHostAddress> present;
  for (const QNetworkAddressEntry& entry : NetworkRemote::PresentAddresses()) {
    present << entry.ip();
  }
  const QList<QHostAddress> listening =
      all ? present : NetworkRemote::ListenAddresses(false, networks, present);
  const QStringList hosts =
      pairinglink::Hosts(listening, QHostInfo::localHostName());

  const RemotePairing::Offer offer = pairing->PairingOffer();
  const QString code = offer.code;
  const QString link =
      pairinglink::Link(hosts, port, pairing->server_id(), offer.link_secret);
  if (link != shown_link_) {
    shown_link_ = link;
    const int module_size = qMax(2, fontMetrics().height() / 5);
    ui_->pairing_qr->setPixmap(
        QPixmap::fromImage(pairinglink::QrCode(link, module_size)));
    QStringList words = code.split('-');
    // On one line, which the phones split into words when it's pasted.
    shown_code_ = words.join(' ');
    // Two lines of four, as the phones show them.
    ui_->pairing_code->setText(words.mid(0, 4).join(' ') + "\n" +
                               words.mid(4).join(' '));
    ui_->pairing_hosts->setText(
        // TRANSLATORS: Under the pairing code. %1 is a list of this
        // computer's addresses, such as "192.168.1.20, zem.local", and %2 the
        // port number.
        tr("Addresses in the code: %1, port %2")
            .arg(QLocale().createSeparatedList(hosts))
            .arg(port));
  }

  QStringList phones;
  for (const RemotePairing::Client& client : pairing->Clients()) {
    phones << client.device_id;
  }
  if (phones == shown_phones_) return;
  shown_phones_ = phones;

  const QString current =
      ui_->paired_phones->currentItem()
          ? ui_->paired_phones->currentItem()->data(Qt::UserRole).toString()
          : QString();
  ui_->paired_phones->clear();
  for (const RemotePairing::Client& client : pairing->Clients()) {
    QString platform;
    switch (client.platform) {
      case cpb::remote::CLIENT_PLATFORM_ANDROID:
        platform = "Android";
        break;
      case cpb::remote::CLIENT_PLATFORM_IOS:
        platform = "iOS";
        break;
      default:
        break;
    }
    const QString paired = QLocale().toString(client.paired_at.toLocalTime(),
                                              QLocale::ShortFormat);
    QString text =
        platform.isEmpty()
            // TRANSLATORS: A row in the list of paired devices. %1 is the
            // device's name, and %2 when it paired.
            ? tr("%1, paired %2").arg(client.name, paired)
            // TRANSLATORS: A row in the list of paired devices. %1 is the
            // device's name, %2 Android or iOS, and %3 when it paired.
            : tr("%1 (%2), paired %3").arg(client.name, platform, paired);
    QListWidgetItem* item = new QListWidgetItem(text, ui_->paired_phones);
    item->setData(Qt::UserRole, client.device_id);
    item->setData(Qt::UserRole + 1, client.name);
    if (client.device_id == current) ui_->paired_phones->setCurrentItem(item);
  }
  if (ui_->paired_phones->count() == 0) {
    // TRANSLATORS: In the list of paired devices, when there are none.
    QListWidgetItem* item =
        new QListWidgetItem(tr("No devices paired yet"), ui_->paired_phones);
    item->setFlags(Qt::NoItemFlags);
  }
  ui_->forget_phone->setEnabled(ui_->paired_phones->currentItem() != nullptr);
}

void NetworkRemoteSettingsPage::NewPairingCode() {
  if (RemotePairing* pairing = this->pairing()) {
    pairing->NewPairingOffer();
    UpdatePairing();
  }
}

void NetworkRemoteSettingsPage::CopyPairingCode() {
  if (shown_code_.isEmpty()) return;
  QApplication::clipboard()->setText(shown_code_);
}

void NetworkRemoteSettingsPage::CopyPairingLink() {
  if (shown_link_.isEmpty()) return;
  QApplication::clipboard()->setText(shown_link_);
}

void NetworkRemoteSettingsPage::ForgetPhone() {
  QListWidgetItem* item = ui_->paired_phones->currentItem();
  if (!item) return;
  const QString device_id = item->data(Qt::UserRole).toString();
  if (device_id.isEmpty()) return;

  if (QMessageBox::question(
          this,
          // TRANSLATORS: The title of the question asked before forgetting a
          // paired device.
          tr("Forget this device?"),
          // TRANSLATORS: Asked before forgetting a paired device. %1 is its
          // name.
          Utilities::AsPlainText(
              tr("%1 will be disconnected, and has to pair again to connect.")
                  .arg(item->data(Qt::UserRole + 1).toString()))) !=
      QMessageBox::Yes) {
    return;
  }
  dialog()->app()->network_remote()->ForgetPairedRemote(device_id);
  UpdatePairing();
}
