#include "acpievents.h"
#include <QSocketNotifier>
#include <cerrno>
#include <cstring>
#include <fcntl.h>
#include <linux/genetlink.h>
#include <linux/netlink.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <unistd.h>

namespace {
constexpr char FAMILY[] = "acpi_event", GROUP[] = "acpi_mc_group";

// Calls f(type, payload, length) for each attribute; stops at the first malformed one.
template <class F> void forAttrs(const char *p, size_t len, F f) {
    while (len >= NLA_HDRLEN) {
        nlattr a;
        memcpy(&a, p, sizeof a);
        if (a.nla_len < NLA_HDRLEN || a.nla_len > len) return;
        f(a.nla_type & NLA_TYPE_MASK, p + NLA_HDRLEN, size_t(a.nla_len - NLA_HDRLEN));
        const size_t step = NLA_ALIGN(a.nla_len);
        if (step >= len) return;
        p += step;
        len -= step;
    }
}

// Calls f(header, message) for each netlink message; stops at the first malformed one.
template <class F> void forMessages(const char *p, size_t len, F f) {
    while (len >= NLMSG_HDRLEN) {
        nlmsghdr h;
        memcpy(&h, p, sizeof h);
        if (h.nlmsg_len < NLMSG_HDRLEN || h.nlmsg_len > len) return;
        f(h, p);
        const size_t step = NLMSG_ALIGN(h.nlmsg_len);
        if (step >= len) return;
        p += step;
        len -= step;
    }
}

std::string cstr(const char *s, size_t max) { return std::string(s, strnlen(s, max)); }

// CTRL_CMD_GETFAMILY "acpi_event": the family id and the id of its multicast group.
bool resolve(int fd, uint16_t *family, uint32_t *group) {
    struct { nlmsghdr n; genlmsghdr g; char attrs[32]; } req{};
    const nlattr name{uint16_t(NLA_HDRLEN + sizeof FAMILY), CTRL_ATTR_FAMILY_NAME};
    memcpy(req.attrs, &name, sizeof name);
    memcpy(req.attrs + NLA_HDRLEN, FAMILY, sizeof FAMILY);
    req.n.nlmsg_len = NLMSG_HDRLEN + GENL_HDRLEN + NLA_ALIGN(name.nla_len);
    req.n.nlmsg_type = GENL_ID_CTRL;
    req.n.nlmsg_flags = NLM_F_REQUEST;
    req.n.nlmsg_seq = 1;
    req.g.cmd = CTRL_CMD_GETFAMILY;
    req.g.version = 1;
    if (::send(fd, &req, req.n.nlmsg_len, 0) < 0) return false;
    alignas(4) char buf[4096];
    sockaddr_nl sender{}; socklen_t senderLen=sizeof(sender);
    const ssize_t len = ::recvfrom(fd, buf, sizeof buf, MSG_TRUNC, reinterpret_cast<sockaddr*>(&sender), &senderLen);
    if (len <= 0 || size_t(len)>sizeof(buf) || senderLen!=sizeof(sender) || sender.nl_family!=AF_NETLINK || sender.nl_pid!=0) return false;
    *family = 0;
    *group = 0;
    forMessages(buf, size_t(len), [&](const nlmsghdr &h, const char *m) {
        if (h.nlmsg_seq != 1 || h.nlmsg_type != GENL_ID_CTRL || h.nlmsg_len < NLMSG_HDRLEN + GENL_HDRLEN) return;  // NLMSG_ERROR: unknown family
        forAttrs(m + NLMSG_HDRLEN + GENL_HDRLEN, h.nlmsg_len - NLMSG_HDRLEN - GENL_HDRLEN, [&](int t, const char *d, size_t n) {
            if (t == CTRL_ATTR_FAMILY_ID && n >= 2) memcpy(family, d, 2);
            if (t != CTRL_ATTR_MCAST_GROUPS) return;
            forAttrs(d, n, [&](int, const char *gd, size_t gn) {
                std::string gname;
                uint32_t gid = 0;
                forAttrs(gd, gn, [&](int gt, const char *v, size_t vn) {
                    if (gt == CTRL_ATTR_MCAST_GRP_NAME) gname = cstr(v, vn);
                    if (gt == CTRL_ATTR_MCAST_GRP_ID && vn >= 4) memcpy(&gid, v, 4);
                });
                if (gname == GROUP) *group = gid;
            });
        });
    });
    return *family != 0 && *group != 0;
}
} // namespace

AcpiEvents::AcpiEvents(QObject *parent) : QObject(parent) {
    const int fd = ::socket(AF_NETLINK, SOCK_RAW | SOCK_CLOEXEC, NETLINK_GENERIC);
    if (fd < 0) return;
    const timeval wait{0, 500000};  // the family lookup must never hang the GUI
    if (::setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &wait, sizeof wait) != 0) { ::close(fd); return; }
    uint32_t group = 0;
    if (!resolve(fd, &family_, &group) || ::setsockopt(fd, SOL_NETLINK, NETLINK_ADD_MEMBERSHIP, &group, sizeof group) != 0
        || ::fcntl(fd, F_SETFL, O_NONBLOCK) != 0) {
        ::close(fd);
        return;
    }
    fd_ = fd;
    auto *n = new QSocketNotifier(fd, QSocketNotifier::Read, this);
    connect(n, &QSocketNotifier::activated, this, &AcpiEvents::drain);
    connect(this, &QObject::destroyed, [fd] { ::close(fd); });
}

void AcpiEvents::drain() {
    alignas(4) char buf[8192];
    // Bound each activation; a busy multicast group must not monopolize Qt.
    for (int i=0;i<64;++i) {
        sockaddr_nl sender{}; socklen_t senderLen=sizeof(sender);
        const ssize_t len=::recvfrom(fd_,buf,sizeof(buf),MSG_TRUNC,reinterpret_cast<sockaddr*>(&sender),&senderLen);
        if(len<0 && errno==EINTR)continue;
        if(len<0 && errno==ENOBUFS){Q_EMIT captureGap();continue;}
        if(len<=0)return;
        if(size_t(len)>sizeof(buf)||senderLen!=sizeof(sender)||sender.nl_family!=AF_NETLINK||sender.nl_pid!=0){Q_EMIT captureGap();continue;}
        const auto parsed=acpievents::parseChecked(buf,size_t(len),family_);
        if(!parsed){Q_EMIT captureGap();continue;}
        for(const auto &e:*parsed){
            const auto cls=QString::fromStdString(e.deviceClass),id=QString::fromStdString(e.busId);
            Q_EMIT received(cls,id,e.type,e.data);
            Q_EMIT notification(cls,id,e.type,e.data,e.sequence);
        }
    }
}
