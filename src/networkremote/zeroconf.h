#ifndef ZEROCONF_H
#define ZEROCONF_H

#include <QHostAddress>
#include <QList>
#include <QPair>
#include <QString>

class Zeroconf {
 public:
  virtual ~Zeroconf();

  // A TXT record's keys and values, in order.
  typedef QList<QPair<QByteArray, QByteArray>> TxtRecord;

  // Advertises the service. With no |addresses| it goes out on every
  // interface; otherwise only on the interfaces those addresses are on, so
  // clients aren't pointed at an address nothing is listening on. |txt| goes
  // in its TXT record. Publishing again replaces what was published before.
  void Publish(const QString& domain, const QString& type, const QString& name,
               quint16 port,
               const QList<QHostAddress>& addresses = QList<QHostAddress>(),
               const TxtRecord& txt = TxtRecord());

  // |txt| as the strings of a TXT record, each "key=value".
  static QList<QByteArray> TxtStrings(const TxtRecord& txt);

  // Withdraws whatever Publish advertised.
  void Unpublish();

  static Zeroconf* GetZeroconf();

  // Truncate a QString to 63 bytes of UTF-8.
  static QByteArray TruncateName(const QString& name);

  // The index of the network interface |address| is assigned to, or -1 if
  // it isn't assigned to any.
  static int InterfaceIndexOf(const QHostAddress& address);

 protected:
  // The TXT record of the service being published.
  const TxtRecord& txt() const { return txt_; }

  virtual void PublishInternal(const QString& domain, const QString& type,
                               const QByteArray& name, quint16 port,
                               const QList<QHostAddress>& addresses) = 0;
  virtual void UnpublishInternal() = 0;

 private:
  static Zeroconf* sInstance;
  bool published_ = false;
  TxtRecord txt_;
};

#endif  // ZEROCONF_H
