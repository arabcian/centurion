#include "distroprofile.h"
#include <QCoreApplication>
#include <QFile>
#include <cstdio>
int main(int argc, char **argv) {
    QCoreApplication app(argc, argv);
    QFile f(QString::fromLocal8Bit(argv[1])); f.open(QIODevice::ReadOnly);
    const QList<QByteArray> parts = f.readAll().split('\0');
    for (const QByteArray &p : parts) {
        const QString t = QString::fromUtf8(p);
        const QString fam = distroprofile::familyOf(t);
        const QByteArray pn = distroprofile::osReleaseField(t, QStringLiteral("PRETTY_NAME")).toUtf8().toHex();
        const QByteArray id = distroprofile::osReleaseField(t, QStringLiteral("ID")).toUtf8().toHex();
        const QByteArray lk = distroprofile::osReleaseField(t, QStringLiteral("ID_LIKE")).toUtf8().toHex();
        std::printf("%s|%s|%s|%s\n", qPrintable(fam), pn.constData(), id.constData(), lk.constData());
    }
}
