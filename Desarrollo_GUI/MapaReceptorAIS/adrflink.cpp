#include "adrflink.h"

#include <QAbstractSocket>
#include <QTcpSocket>
#include <QtEndian>

#include <utility>

namespace {
constexpr char kCmdSetGain = 0x14;
constexpr char kCmdReadReg = 0x15;
constexpr char kCmdGetVgain = 0x1A;
constexpr char kCmdAgcSet = 0x1B;
constexpr char kCmdAgcGet = 0x1C;
constexpr int kStatusBytes = 36;                 // nueve palabras de 32 bits
constexpr int kBodyBytes = kStatusBytes + 52;    // mas trece parametros
constexpr int kFrameBytes = 1 + kBodyBytes;
constexpr int kVgainBytes = 7;                   // ok, codigo, pedido_mv, efectivo_mv
constexpr int kAgcSetBytes = 12 + 52;            // activar, ganancia inicial, usar_parametros, trece parametros
constexpr quint32 kRegVga = 30;                  // CR30: bit 2 = pendiente del VGA (0 positiva, 1 negativa)
constexpr int kPollMs = 500;
constexpr int kReplyTimeoutMs = 2000;
constexpr int kConnectTimeoutMs = 4000;
constexpr int kRetryMs = 2000;

quint32 word(const char *p)
{
    return qFromLittleEndian<quint32>(reinterpret_cast<const uchar *>(p));
}

quint16 half(const QByteArray &b, int i)   // u16 little-endian en b[i], b[i+1]
{
    return quint16(uchar(b.at(i)) | (uchar(b.at(i + 1)) << 8));
}

void putWord(QByteArray &b, quint32 v)
{
    uchar w[4];
    qToLittleEndian(v, w);
    b.append(reinterpret_cast<const char *>(w), 4);
}
} // namespace

AdrfLink::AdrfLink(QObject *parent)
    : QObject(parent)
    , m_socket(new QTcpSocket(this))
{
    qRegisterMetaType<AgcStatus>("AgcStatus");
    qRegisterMetaType<VgainStatus>("VgainStatus");
    m_poll.setInterval(kPollMs);
    m_watchdog.setSingleShot(true);
    m_retry.setSingleShot(true);
    m_retry.setInterval(kRetryMs);

    connect(m_socket, &QTcpSocket::connected, this, [this] {
        m_connecting = false;
        m_watchdog.stop();
        m_buffer.clear();
        m_busy = false;
        enqueueCommand(command(Kind::ReadCr30, kCmdReadReg, kRegVga, 2));
        pollStatus();
        m_poll.start();
    });
    connect(m_socket, &QTcpSocket::readyRead, this, &AdrfLink::onReadyRead);
    connect(m_socket, &QTcpSocket::disconnected, this, [this] {
        if (m_wanted)
            drop(tr("El servidor del ADRF cerró la conexión"));
    });
    connect(m_socket, &QTcpSocket::errorOccurred, this, [this](QAbstractSocket::SocketError error) {
        if (!m_wanted)
            return;
        if (error == QAbstractSocket::RemoteHostClosedError)
            drop(tr("El servidor del ADRF cerró la conexión"));
        else
            drop(m_connecting ? tr("No se pudo conectar con el servidor del ADRF (%1:%2): %3")
                                    .arg(m_host).arg(m_port).arg(m_socket->errorString())
                              : tr("Error en el enlace con el servidor del ADRF: %1").arg(m_socket->errorString()));
    });
    connect(&m_poll, &QTimer::timeout, this, &AdrfLink::pollStatus);
    connect(&m_watchdog, &QTimer::timeout, this, &AdrfLink::onTimeout);
    connect(&m_retry, &QTimer::timeout, this, &AdrfLink::connectNow);
}

AdrfLink::~AdrfLink()
{
    m_wanted = false;
    m_socket->abort();
}

void AdrfLink::open(const QString &host, quint16 port)
{
    if (m_wanted && host == m_host && port == m_port)
        return;
    close();
    m_host = host;
    m_port = port;
    m_wanted = true;
    m_lastMessage.clear();
    connectNow();
}

void AdrfLink::close()
{
    const bool wasLinked = m_linked;
    m_wanted = false;
    m_poll.stop();
    m_watchdog.stop();
    m_retry.stop();
    m_connecting = false;
    m_socket->abort();
    m_buffer.clear();
    m_busy = false;
    m_commands.clear();
    m_polls.clear();
    if (wasLinked)
        setLink(false, tr("Enlace con el ADRF cerrado"));
    m_lastMessage.clear();
}

void AdrfLink::connectNow()
{
    if (!m_wanted)
        return;
    m_connecting = true;
    m_buffer.clear();
    m_watchdog.start(kConnectTimeoutMs);
    m_socket->connectToHost(m_host, m_port);
}

AdrfLink::Request AdrfLink::command(Kind kind, char cmd, quint32 payload, int replyBytes, double value)
{
    Request r;
    r.kind = kind;
    r.bytes.append(cmd);
    putWord(r.bytes, payload);
    r.replyBytes = replyBytes;
    r.value = value;
    return r;
}

void AdrfLink::setGain(double gainDb)
{
    const double g = qBound(0.0, gainDb, 60.0);
    if (m_socket->state() != QAbstractSocket::ConnectedState) {
        emit gainCommandDone(false, g);
        return;
    }
    // Una orden de ganancia nueva reemplaza a otra que todavia no salio: solo importa la ultima
    for (int i = m_commands.size() - 1; i >= 0; --i)
        if (m_commands.at(i).kind == Kind::SetGain)
            m_commands.removeAt(i);
    enqueueCommand(command(Kind::SetGain, kCmdSetGain, quint32(qRound(g * 1000.0)), 1, g));
}

void AdrfLink::setAgcEnabled(bool enabled)
{
    if (m_socket->state() != QAbstractSocket::ConnectedState) {
        emit agcCommandDone(false, enabled);
        return;
    }
    enqueueCommand(command(Kind::AgcSetHead, kCmdAgcSet, kAgcSetBytes, 1, enabled ? 1.0 : 0.0));
}

void AdrfLink::pollStatus()
{
    if (m_socket->state() != QAbstractSocket::ConnectedState || !m_polls.isEmpty())
        return; // la vuelta anterior todavia no termino
    m_polls.append(command(Kind::AgcGet, kCmdAgcGet, 0, kFrameBytes));
    m_polls.append(command(Kind::VgainGet, kCmdGetVgain, 0, kVgainBytes));
    sendNext();
}

void AdrfLink::enqueueCommand(const Request &request, bool front)
{
    if (front)
        m_commands.prepend(request);
    else
        m_commands.append(request);
    sendNext();
}

void AdrfLink::sendNext()
{
    if (m_busy || m_socket->state() != QAbstractSocket::ConnectedState)
        return;
    QList<Request> &queue = !m_commands.isEmpty() ? m_commands : m_polls;
    if (queue.isEmpty())
        return;
    m_current = queue.takeFirst();
    m_busy = true;
    m_buffer.clear();
    m_socket->write(m_current.bytes);
    m_watchdog.start(kReplyTimeoutMs);
}

void AdrfLink::onReadyRead()
{
    m_buffer += m_socket->readAll();
    while (m_busy && m_buffer.size() >= m_current.replyBytes) {
        const QByteArray reply = m_buffer.left(m_current.replyBytes);
        m_buffer.remove(0, m_current.replyBytes);
        m_watchdog.stop();
        m_busy = false;
        const Request done = m_current;
        if (!m_linked)
            setLink(true, tr("Enlace con el servidor del ADRF en %1:%2").arg(m_host).arg(m_port));
        handleReply(done, reply);
        sendNext();
    }
}

void AdrfLink::handleReply(const Request &request, const QByteArray &reply)
{
    const bool ok = !reply.isEmpty() && reply.at(0) == 0x01;
    switch (request.kind) {
    case Kind::AgcGet: {
        AgcStatus status;
        if (parse(reply, &status))
            emit statusUpdated(status);
        break;
    }
    case Kind::VgainGet: {
        if (reply.size() < kVgainBytes)
            break;
        VgainStatus v;
        v.available = ok;
        v.code = half(reply, 1);
        v.requestedMv = half(reply, 3);
        v.effectiveMv = half(reply, 5);
        emit vgainUpdated(v);
        break;
    }
    case Kind::SetGain:
        emit gainCommandDone(ok, request.value);
        // Despues de cambiar la ganancia: con que pendiente quedo el VGA, y el estado nuevo sin esperar la proxima vuelta
        enqueueCommand(command(Kind::ReadCr30, kCmdReadReg, kRegVga, 2));
        pollStatus();
        break;
    case Kind::AgcSetHead:
        if (ok) {
            Request body;
            body.kind = Kind::AgcSetBody;
            putWord(body.bytes, request.value != 0.0 ? 1u : 0u);   // activar
            putWord(body.bytes, quint32(-1));                       // ganancia inicial: no cambiarla
            putWord(body.bytes, 0u);                                // usar_parametros: no, los que tiene el servidor
            body.bytes.append(QByteArray(52, '\0'));
            body.replyBytes = 1;
            body.value = request.value;
            enqueueCommand(body, true);                              // tiene que ir enseguida: el servidor la espera
        } else {
            emit agcCommandDone(false, request.value != 0.0);
        }
        break;
    case Kind::AgcSetBody:
        emit agcCommandDone(ok, request.value != 0.0);
        pollStatus();
        break;
    case Kind::ReadCr30:
        if (ok && reply.size() >= 2)
            emit slopeUpdated((uchar(reply.at(1)) >> 2) & 1u);
        break;
    }
}

void AdrfLink::onTimeout()
{
    if (m_connecting) {
        drop(tr("Sin respuesta del servidor del ADRF en %1:%2").arg(m_host).arg(m_port));
    } else if (m_buffer.size() == 1 && m_buffer.at(0) == 0) {
        drop(m_current.kind == Kind::AgcGet ? tr("El servidor del ADRF no conoce el comando del AGC: ¿es una versión anterior?")
                                            : tr("El servidor del ADRF no conoce el comando 0x%1: ¿es una versión anterior?")
                                                  .arg(uchar(m_current.bytes.at(0)), 2, 16, QLatin1Char('0')));
    } else {
        drop(tr("El servidor del ADRF no contesta (%1:%2): ¿hay otro cliente conectado a ese puerto?").arg(m_host).arg(m_port));
    }
}

void AdrfLink::drop(const QString &message)
{
    m_poll.stop();
    m_watchdog.stop();
    m_connecting = false;
    m_socket->blockSignals(true); // abort() emite disconnected(): ya se esta tratando
    m_socket->abort();
    m_socket->blockSignals(false);
    m_buffer.clear();
    // Las ordenes pendientes no se mandan despues de reconectar: se informan como fallidas
    QList<Request> pending = m_commands;
    if (m_busy)
        pending.prepend(m_current);
    m_busy = false;
    m_commands.clear();
    m_polls.clear();
    for (const Request &r : std::as_const(pending)) {
        if (r.kind == Kind::SetGain)
            emit gainCommandDone(false, r.value);
        else if (r.kind == Kind::AgcSetHead || r.kind == Kind::AgcSetBody)
            emit agcCommandDone(false, r.value != 0.0);
    }
    if (m_linked || message != m_lastMessage)
        setLink(false, message);
    if (m_wanted)
        m_retry.start();
}

void AdrfLink::setLink(bool linked, const QString &message)
{
    m_linked = linked;
    m_lastMessage = message;
    emit linkChanged(linked, message);
}

bool AdrfLink::parse(const QByteArray &frame, AgcStatus *out)
{
    if (frame.size() < kFrameBytes)
        return false;
    const char *d = frame.constData() + 1;
    AgcStatus s;
    s.available = frame.at(0) == 0x01;
    s.active = word(d) != 0;
    s.gainDb = qint32(word(d + 4)) / 1000.0;
    s.bursts = word(d + 8);
    s.changes = word(d + 12);
    s.protections = word(d + 16);
    s.lastPeak = word(d + 20);
    s.serverMs = word(d + 24);
    s.seq = word(d + 28);
    s.errors = word(d + 32);
    const char *p = d + kStatusBytes; // objetivo, ventana, percentil, zona muerta, kp, paso max, liberacion, paso lib, proteccion, gmin, gmax, planta, ginicial
    s.target = word(p);
    s.window = int(word(p + 4));
    s.percentile = word(p + 8) / 100.0;
    s.deadZoneDb = word(p + 12) / 100.0;
    s.minGainDb = word(p + 36) / 1000.0;
    s.maxGainDb = word(p + 40) / 1000.0;
    *out = s;
    return true;
}
