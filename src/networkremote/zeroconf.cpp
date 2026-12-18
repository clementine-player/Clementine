#include "zeroconf.h"

#include "config.h"

#ifdef HAVE_DBUS
#include "avahi.h"
#endif

#ifdef Q_OS_DARWIN
#include "bonjour.h"
#endif

#ifdef Q_OS_WIN32
#include "windowsdnssd.h"
#endif

#include <QNetworkInterface>

Zeroconf* Zeroconf::sInstance = nullptr;

Zeroconf::~Zeroconf() {}

Zeroconf* Zeroconf::GetZeroconf() {
  if (!sInstance) {
#ifdef HAVE_DBUS
    sInstance = new Avahi;
#endif  // HAVE_DBUS
#ifdef Q_OS_DARWIN
    sInstance = new Bonjour;
#endif
#ifdef Q_OS_WIN32
    if (WindowsDnsSd::IsAvailable()) {
      sInstance = new WindowsDnsSd;
    }
#endif
  }

  return sInstance;
}

QByteArray Zeroconf::TruncateName(const QString& name) {
  QByteArray utf8 = name.toUtf8();
  // Truncate to 62 bytes plus an explicit trailing NUL so the name stays
  // within the 63-byte DNS label limit.
  if (utf8.size() > 62) {
    int len = 62;
    // Back up across UTF-8 continuation bytes so we never split a codepoint.
    while (len > 0 &&
           (static_cast<unsigned char>(utf8.at(len)) & 0xC0) == 0x80) {
      --len;
    }
    utf8.truncate(len);
  }
  // NULL-terminate the string.
  utf8.append('\0');
  return utf8;
}

void Zeroconf::Publish(const QString& domain, const QString& type,
                       const QString& name, quint16 port,
                       const QList<QHostAddress>& addresses,
                       const TxtRecord& txt) {
  Unpublish();
  txt_ = txt;
  QByteArray truncated_name = TruncateName(name);
  PublishInternal(domain, type, truncated_name, port, addresses);
  published_ = true;
}

QList<QByteArray> Zeroconf::TxtStrings(const TxtRecord& txt) {
  QList<QByteArray> strings;
  for (const QPair<QByteArray, QByteArray>& entry : txt) {
    strings << entry.first + '=' + entry.second;
  }
  return strings;
}

void Zeroconf::Unpublish() {
  if (!published_) return;
  UnpublishInternal();
  published_ = false;
}

int Zeroconf::InterfaceIndexOf(const QHostAddress& address) {
  for (const QNetworkInterface& iface : QNetworkInterface::allInterfaces()) {
    for (const QNetworkAddressEntry& entry : iface.addressEntries()) {
      if (entry.ip() == address) return iface.index();
    }
  }
  return -1;
}
