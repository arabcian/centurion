#pragma once

#include <QObject>
#include <QString>

class QWidget;

class LightingAccess : public QObject {
    Q_OBJECT
public:
    explicit LightingAccess(QObject *parent = nullptr) : QObject(parent) {}

    bool granted() const { return granted_; }
    bool pending() const { return pending_; }
    quint64 session() const { return granted_ ? session_ : 0; }
    void grant();
    void release();
    QWidget *controls(QWidget *parent);

    Q_SIGNAL void changed();
    Q_SIGNAL void failed(const QString &error);

private:
    bool granted_ = false;
    bool pending_ = false;
    bool discardReply_ = false;
    quint64 session_ = 0;
    QString error_;
};
