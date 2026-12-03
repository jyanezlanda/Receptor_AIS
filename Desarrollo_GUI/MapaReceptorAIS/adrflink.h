#ifndef ADRFLINK_H
#define ADRFLINK_H

#include <QByteArray>
#include <QList>
#include <QMetaType>
#include <QObject>
#include <QString>
#include <QTimer>

class QTcpSocket;

// Estado del AGC del servidor del ADRF (respuesta de AGC_GET).
struct AgcStatus
{
    bool available = false;   // el servidor tiene el DAC (-d) y los registros por rafaga: el AGC existe
    bool active = false;
    double gainDb = 0.0;      // ganancia actual del ADRF
    quint32 bursts = 0;       // rafagas procesadas desde que se activo
    quint32 changes = 0;      // cambios de ganancia
    quint32 protections = 0;  // veces que actuo la proteccion de nivel
    quint32 lastPeak = 0;     // pico de la ultima rafaga
    quint32 serverMs = 0;     // reloj del servidor
    quint32 seq = 0;          // rafagas registradas por la FPGA
    quint32 errors = 0;       // cambios de ganancia que fallaron
    double target = 0.0;      // nivel pico objetivo
    int window = 0;           // rafagas de la ventana
    double percentile = 0.0;
    double deadZoneDb = 0.0;
    double minGainDb = 0.0;
    double maxGainDb = 0.0;
};
Q_DECLARE_METATYPE(AgcStatus)

// Tension de VGAIN que entrega el DAC (respuesta de GET_VGAIN).
struct VgainStatus
{
    bool available = false;   // el servidor maneja VGAIN por el DAC (-d)
    int code = 0;             // codigo del DAC
    int requestedMv = 0;      // tension que pidio el driver
    int effectiveMv = 0;      // tension que da ese codigo (menor que la pedida si el DAC no llega)
};
Q_DECLARE_METATYPE(VgainStatus)

/*
 * Enlace con el servidor del ADRF de la Red Pitaya (adrf_server, puerto 1005). Dos veces por segundo consulta el estado del AGC
 * (AGC_GET) y la tension de VGAIN (GET_VGAIN). Ademas manda las ordenes de la pestana Receptor: fijar la ganancia (SET_GAIN),
 * activar o desactivar el AGC (AGC_SET, sin tocar sus parametros) y leer CR30 para saber con que pendiente quedo el VGA.
 * Si se pierde el enlace o el servidor no contesta, lo dice y reintenta cada dos segundos mientras siga abierto. El servidor atiende
 * un cliente a la vez: con otro conectado (por ejemplo un notebook) no contesta y el enlace queda reintentando.
 *
 * Protocolo (little-endian): un byte de comando y cuatro de payload; una consulta a la vez. Las ordenes pasan antes que las consultas
 * periodicas. La inversion de la pendiente del VGA (por encima de ~31 dB) la hace el driver del servidor al fijar la ganancia
 * (ADRF6850_VGA_DOBLE_PENDIENTE): asi la ganancia llega a 60 dB con VGAIN <= 775 mV, dentro de lo que da el DAC.
 */
class AdrfLink : public QObject
{
    Q_OBJECT

public:
    explicit AdrfLink(QObject *parent = nullptr);
    ~AdrfLink() override;

    void open(const QString &host, quint16 port);
    void close();
    bool isOpen() const { return m_wanted; }
    bool isLinked() const { return m_linked; }

    // Decodifica una respuesta completa de AGC_GET (89 bytes). Falso si es corta.
    static bool parse(const QByteArray &frame, AgcStatus *out);

public slots:
    void setGain(double gainDb);          // SET_GAIN; contesta con gainCommandDone
    void setAgcEnabled(bool enabled);     // AGC_SET sin parametros nuevos ni ganancia inicial; contesta con agcCommandDone

signals:
    void statusUpdated(const AgcStatus &status);
    void vgainUpdated(const VgainStatus &status);
    void slopeUpdated(bool negative);                      // CR30 bit 2: 0 = pendiente positiva, 1 = negativa
    void gainCommandDone(bool ok, double gainDb);
    void agcCommandDone(bool ok, bool enabled);
    void linkChanged(bool linked, const QString &message);

private:
    enum class Kind { AgcGet, VgainGet, SetGain, AgcSetHead, AgcSetBody, ReadCr30 };
    struct Request
    {
        Kind kind = Kind::AgcGet;
        QByteArray bytes;     // lo que se manda
        int replyBytes = 1;   // largo de la respuesta
        double value = 0.0;   // ganancia pedida, o 1/0 para activar/desactivar el AGC
    };

    void connectNow();
    void pollStatus();
    void enqueueCommand(const Request &request, bool front = false);
    void sendNext();
    void onReadyRead();
    void handleReply(const Request &request, const QByteArray &reply);
    void onTimeout();
    void drop(const QString &message);
    void setLink(bool linked, const QString &message);
    static Request command(Kind kind, char cmd, quint32 payload, int replyBytes, double value = 0.0);

    QTcpSocket *m_socket = nullptr;
    QTimer m_poll;
    QTimer m_watchdog;
    QTimer m_retry;
    QString m_host;
    quint16 m_port = 1005;
    bool m_wanted = false;
    bool m_linked = false;
    bool m_connecting = false;
    QString m_lastMessage;
    QByteArray m_buffer;
    QList<Request> m_commands;   // ordenes del usuario: van primero
    QList<Request> m_polls;      // consultas periodicas
    bool m_busy = false;
    Request m_current;
};

#endif // ADRFLINK_H
