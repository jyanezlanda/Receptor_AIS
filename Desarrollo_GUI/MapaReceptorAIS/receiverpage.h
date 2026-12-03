#ifndef RECEIVERPAGE_H
#define RECEIVERPAGE_H

#include "adrflink.h"
#include "aisdecoder.h"
#include "sessionlogger.h"

#include <QElapsedTimer>
#include <QTimer>
#include <QWidget>

class QCheckBox;
class QDoubleSpinBox;
class QGroupBox;
class QLabel;
class QLineEdit;
class QProgressBar;
class QPushButton;
class QSlider;
class QSpinBox;
class TracePlot;

/*
 * Pestana "Receptor": estado de cada canal del receptor (nivel, squelch, FIFO, contadores del armado de tramas), estado del AGC del
 * servidor del ADRF, un grafico de la ganancia y del pico de cada rafaga de los ultimos dos minutos y el control del registro CSV.
 * La ganancia del VGA se puede fijar a mano (0 a 60 dB) con un slider: mover el slider desactiva el AGC del servidor, y la casilla
 * "AGC automatico" lo vuelve a activar sin cambiar la ganancia. La inversion de la pendiente del VGA la hace el servidor; aca se
 * muestra la pendiente con que quedo (CR30) y la tension de VGAIN que da el DAC.
 */
class ReceiverPage : public QWidget
{
    Q_OBJECT

public:
    explicit ReceiverPage(QWidget *parent = nullptr);

    quint16 controlPort() const;   // puerto del servidor del ADRF
    void saveSettings() const;

public slots:
    void setReceiverActive(bool active);                                       // receptor conectado o no
    void setChannelCount(int count);                                           // canales del servidor de datos: 1 o 2
    void setReceiverStatus(int channel, quint32 level, bool squelchOpen, quint32 fifoWords);   // canal 0 = A, 1 = B
    void setAgcLink(bool linked, const QString &message);
    void setAgcStatus(const AgcStatus &status);
    void setVgainStatus(const VgainStatus &status);
    void setVgaSlope(bool negative);
    void setGainCommandResult(bool ok, double gainDb);                         // respuesta a gainRequested
    void setAgcCommandResult(bool ok, bool enabled);                           // respuesta a agcEnableRequested
    void setDecoderStats(int channel, const AisDecoder::Stats &stats);
    void setLoggerResult(bool active, const QString &text);                    // respuesta a loggingRequested

signals:
    void gainRequested(double gainDb);
    void agcEnableRequested(bool enabled);
    void controlPortChanged(quint16 port);
    void loggingRequested(bool on, const QString &folder);
    void statusRow(const StatusRow &row);                                      // una por segundo y por canal, con el receptor conectado

private:
    // Lo que se muestra y se acumula de cada canal
    struct Channel
    {
        QGroupBox *box = nullptr;
        QProgressBar *level = nullptr;
        QLabel *levelPeak = nullptr;
        QLabel *squelch = nullptr;
        QLabel *fifo = nullptr;
        QLabel *burstRate = nullptr;
        QLabel *messages = nullptr;
        QLabel *frames = nullptr;
        QLabel *badFcs = nullptr;
        QLabel *discarded = nullptr;
        QLabel *aborted = nullptr;
        QElapsedTimer displayTimer;
        bool squelchWas = false;
        int edges = 0;
        quint32 peakSecond = 0;
        quint32 levelNow = 0;
        bool squelchOpen = false;
        quint32 fifoWords = 0;
        double burstsPerSecond = 0.0;
        AisDecoder::Stats stats;
    };

    void onSecond();
    void resetDisplay();
    QGroupBox *makeGainBox();
    void onUserGain(double gainDb);       // el usuario movio el slider o el spinbox
    void showGain(double gainDb);         // pone slider y spinbox en un valor sin disparar una orden
    bool userIsEditingGain() const;
    void updateGainControls();
    QGroupBox *makeChannelBox(Channel &channel, const QString &title);
    static QString count(quint64 value);

    TracePlot *m_plot = nullptr;
    Channel m_ch[2];
    int m_channelCount = 1;
    QLabel *m_agcState = nullptr;
    QLabel *m_gain = nullptr;
    QLabel *m_target = nullptr;
    QLabel *m_lastPeak = nullptr;
    QLabel *m_agcBursts = nullptr;
    QLabel *m_agcChanges = nullptr;
    QLabel *m_agcProtections = nullptr;
    QLabel *m_agcErrors = nullptr;
    QSpinBox *m_port = nullptr;
    QGroupBox *m_gainBox = nullptr;
    QCheckBox *m_agcAuto = nullptr;
    QSlider *m_gainSlider = nullptr;
    QDoubleSpinBox *m_gainSpin = nullptr;
    QLabel *m_vgaInfo = nullptr;
    QLabel *m_gainMessage = nullptr;
    QTimer m_gainDebounce;                // agrupa los movimientos del slider en una sola orden
    double m_pendingGain = 0.0;
    bool m_awaitingGain = false;          // se mando SET_GAIN y no volvio la respuesta
    bool m_awaitingAgc = false;           // se mando AGC_SET y no volvio la respuesta
    int m_slope = -1;                     // pendiente del VGA segun CR30: -1 sin leer, 0 positiva, 1 negativa
    VgainStatus m_vgain;
    QCheckBox *m_csvCheck = nullptr;
    QLineEdit *m_csvFolder = nullptr;
    QPushButton *m_csvBrowse = nullptr;
    QLabel *m_csvInfo = nullptr;
    QTimer m_second;
    QElapsedTimer m_rateTimer;

    bool m_active = false;
    bool m_agcLinked = false;
    AgcStatus m_agc;
    quint16 m_lastPort = 1005;
};

#endif // RECEIVERPAGE_H
