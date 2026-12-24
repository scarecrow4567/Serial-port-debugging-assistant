/* =====================================================================
 * 橙火串口调试助手 · 自动化自测
 *
 * 覆盖范围：
 *   A. 纯逻辑（不需要任何硬件）：HEX 解析/格式化、参数映射、组包
 *   B. 界面层（offscreen 平台，不需要显示器）：配置读取、接收管线、
 *      计数、时间戳、导出、快捷指令、异常复位、自动发送校验
 *   C. 设备层错误路径：不存在的串口、非法参数
 *   D. 真实串口回环（可选）：有串口对/自环时自动执行，否则跳过
 *
 * 说明：测试里用 QMetaObject::invokeMethod 调用私有槽 onDataReceived，
 *       效果与"串口真的收到这批数据"完全一致，因此可以脱离硬件验证接收链路。
 * ===================================================================== */

#include <QtTest>                                    // QTest 测试框架
#include <QApplication>                              // 应用程序对象（界面测试需要）
#include <QTextStream>                               // 输出报告
#include <QTextEdit>                                 // 接收区
#include <QComboBox>                                 // 下拉框
#include <QCheckBox>                                 // 复选框
#include <QRadioButton>                              // 单选框
#include <QPushButton>                               // 按钮
#include <QLineEdit>                                 // 输入框
#include <QLabel>                                    // 标签
#include <QListWidget>                               // 快捷指令列表
#include <QTimer>                                    // 定时器
#include <QMessageBox>                               // 弹窗（测试中会被自动关闭）
#include <QTemporaryDir>                             // 临时目录（导出文件）
#include <QFile>                                     // 文件读写
#include <QFileInfo>                                 // 文件信息
#include <QElapsedTimer>                             // 计时
#include <QRegularExpression>                        // 正则断言
#include <QIntValidator>                             // 周期输入框校验器
#include <QSerialPort>                               // 对端串口（回环测试用）
#include <cstdio>                                    // setvbuf / fprintf / fwrite

#include "serialportmanager.h"                       // 被测：设备层
#include "widget.h"                                  // 被测：界面层

/* ---------------------------------------------------------------------
 * 辅助：自动关闭弹窗
 * 界面上很多错误路径会弹 QMessageBox（模态，会阻塞测试）。
 * 这里放一个常驻定时器，发现弹窗就关掉，测试才能继续往下走。
 * --------------------------------------------------------------------- */
class DialogCloser : public QObject
{
    Q_OBJECT
public:
    explicit DialogCloser(QObject *parent = nullptr) : QObject(parent)
    {
        m_timer.setInterval(50);                     // 每 50ms 检查一次
        connect(&m_timer, &QTimer::timeout, this, &DialogCloser::closeOne);
        m_timer.start();                             // 启动
    }

    int closedCount() const { return m_closed; }     // 一共关掉了几个弹窗

private slots:
    void closeOne()                                  // 关闭一个弹窗
    {
        const QWidgetList widgets = QApplication::topLevelWidgets(); // 所有顶层窗口
        for (QWidget *w : widgets) {                 // 逐个检查
            if (auto *box = qobject_cast<QMessageBox *>(w)) { // 是消息框
                ++m_closed;                          // 计数
                box->accept();                       // 关闭
                return;                              // 一次只关一个
            }
        }
    }

private:
    QTimer m_timer;                                  // 检查定时器
    int m_closed = 0;                                // 已关闭数量
};

/* ---------------------------------------------------------------------
 * 辅助函数
 * --------------------------------------------------------------------- */

/* 调用界面层的私有槽 onDataReceived，等价于"串口收到这批数据" */
static void feed(Widget &w, const QByteArray &data)
{
    const bool ok = QMetaObject::invokeMethod(&w, "onDataReceived",
                                             Qt::DirectConnection,
                                             Q_ARG(QByteArray, data));
    Q_ASSERT(ok);                                    // 调用必须成功
    Q_UNUSED(ok);
}

/* 停掉会干扰测试的定时器（端口扫描、显示刷新、状态提示、循环发送） */
static void stopAllTimers(Widget &w)
{
    const QStringList names = { QStringLiteral("portScanTimer"), QStringLiteral("flushTimer"),
                                QStringLiteral("statusTimer"), QStringLiteral("autoSendTimer") };
    for (const QString &name : names) {              // 逐个查找
        if (QTimer *t = w.findChild<QTimer *>(name)) // 找到定时器
            t->stop();                               // 停掉
    }
}

/* 读取接收区当前显示的文本 */
static QString displayText(Widget &w)
{
    QTextEdit *recv = w.findChild<QTextEdit *>(QStringLiteral("textEdit"));
    return recv ? recv->toPlainText() : QString();
}

/* ---------------------------------------------------------------------
 * 回环测试（可选，需要真实串口）
 * --------------------------------------------------------------------- */

/* 从对端串口读满 expected 字节，最多等 timeoutMs 毫秒 */
static QByteArray readFromPort(QSerialPort &port, int expected, int timeoutMs)
{
    QByteArray got;                                  // 已读到的数据
    QElapsedTimer timer;                             // 计时器
    timer.start();                                   // 开始计时
    while (got.size() < expected && timer.elapsed() < timeoutMs) { // 没读满且没超时
        QCoreApplication::processEvents(QEventLoop::AllEvents, 10); // 让事件循环转起来
        got += port.readAll();                       // 读走缓冲区
    }
    return got;                                      // 返回读到的数据
}

/* 设备层回环：被测端发 → （对端回射 / 自环）→ 被测端收 */
static bool deviceLoopback(const QString &portA, const QString &portB, QString *report)
{
    const bool selfLoop = portB.isEmpty();           // 没有对端 → 自环（TX-RX 短接）

    SerialPortManager dut;                           // 被测对象：设备层
    SerialPortManager::Config cfg;                   // 配置
    cfg.portName = portA;                            // 端口名
    cfg.baudRate = 115200;                           // 波特率

    QString error;                                   // 错误说明
    if (!dut.openPort(cfg, &error)) {                // 打开被测串口
        *report = QStringLiteral("打开被测串口 %1 失败：%2").arg(portA, error);
        return false;
    }

    QByteArray received;                             // 被测端收到的数据
    QObject::connect(&dut, &SerialPortManager::dataReceived,
                     [&received](const QByteArray &d) { received += d; });

    QSerialPort peer;                                // 对端串口（原始 QSerialPort）
    if (!selfLoop) {                                 // 有对端
        peer.setPortName(portB);                     // 对端端口名
        peer.setBaudRate(115200);                    // 波特率一致
        peer.setDataBits(QSerialPort::Data8);        // 数据位一致
        peer.setStopBits(QSerialPort::OneStop);      // 停止位一致
        peer.setParity(QSerialPort::NoParity);       // 校验位一致
        peer.setFlowControl(QSerialPort::NoFlowControl);
        if (!peer.open(QIODevice::ReadWrite)) {      // 打开对端
            *report = QStringLiteral("打开对端串口 %1 失败：%2").arg(portB, peer.errorString());
            dut.closePort();
            return false;
        }
    }

    const QByteArray payload = QByteArray::fromHex("0102030405AABB"); // 发送内容
    const qint64 written = dut.sendBytes(payload);   // 发送
    if (written != payload.size()) {                 // 写入长度不对
        *report = QStringLiteral("发送失败：期望写入 %1 字节，实际 %2").arg(payload.size()).arg(written);
        dut.closePort();
        return false;
    }

    if (!selfLoop) {                                 // 有对端：先确认对端收到，再回射
        const QByteArray peerGot = readFromPort(peer, payload.size(), 3000);
        if (peerGot.left(payload.size()) != payload) {
            *report = QStringLiteral("对端收到的数据不对：%1").arg(QString::fromLatin1(peerGot.toHex(' ')));
            peer.close();
            dut.closePort();
            return false;
        }
        peer.write(peerGot);                         // 原样回射
    }

    QElapsedTimer timer;                             // 等待被测端收齐
    timer.start();
    while (received.size() < payload.size() && timer.elapsed() < 3000)
        QCoreApplication::processEvents(QEventLoop::AllEvents, 10);

    if (received.left(payload.size()) != payload) {  // 收回的数据不对
        *report = QStringLiteral("被测端收回的数据不对：%1").arg(QString::fromLatin1(received.toHex(' ')));
        if (!selfLoop) peer.close();
        dut.closePort();
        return false;
    }

    if (!selfLoop)
        peer.close();                               // 关闭对端
    dut.closePort();                                 // 关闭被测端
    return true;                                     // 成功
}

/* 界面层端到端：点按钮开串口 → 发 HEX → 对端收；再开自动发送；最后关串口 */
static bool widgetEndToEnd(const QString &portA, const QString &portB, QString *report)
{
    QSerialPort peer;                                // 对端串口
    peer.setPortName(portB);
    peer.setBaudRate(115200);
    peer.setDataBits(QSerialPort::Data8);
    peer.setStopBits(QSerialPort::OneStop);
    peer.setParity(QSerialPort::NoParity);
    peer.setFlowControl(QSerialPort::NoFlowControl);
    if (!peer.open(QIODevice::ReadWrite)) {          // 打开对端
        *report = QStringLiteral("打开对端串口 %1 失败：%2").arg(portB, peer.errorString());
        return false;
    }

    Widget w;                                        // 被测界面
    stopAllTimers(w);                                // 停掉会干扰的定时器（自动发送定时器后面手动控制）
    w.updatePortCombo({ portA });                    // 把端口塞进下拉框
    w.findChild<QComboBox *>(QStringLiteral("comboBox_2"))->setCurrentText(QStringLiteral("115200"));

    QPushButton *openBtn = w.findChild<QPushButton *>(QStringLiteral("pushButton"));
    openBtn->click();                                // 点击"打开串口"
    SerialPortManager *mgr = w.findChild<SerialPortManager *>(QStringLiteral("serialManager"));
    if (!mgr || !mgr->isOpen()) {                    // 没打开成功
        *report = QStringLiteral("界面点击“打开串口”后串口未打开");
        peer.close();
        return false;
    }

    /* ---- 手动发送 HEX ---- */
    w.findChild<QRadioButton *>(QStringLiteral("radioButton_4"))->setChecked(true); // 发送 HEX
    w.findChild<QLineEdit *>(QStringLiteral("lineEdit"))->setText(QStringLiteral("01 02 03"));
    w.findChild<QPushButton *>(QStringLiteral("pushButton_2"))->click();            // 点击发送

    const QByteArray got = readFromPort(peer, 3, 3000);
    if (got.left(3) != QByteArray::fromHex("010203")) { // 对端收到的不是 3 个字节
        *report = QStringLiteral("界面发送 HEX 后对端收到：%1").arg(QString::fromLatin1(got.toHex(' ')));
        peer.close();
        return false;
    }
    if (w.sentBytes() != 3) {                        // 发送计数不对
        *report = QStringLiteral("发送计数应为 3，实际 %1").arg(w.sentBytes());
        peer.close();
        return false;
    }

    /* ---- 自动发送：100ms 一次，跑 600ms 应该发出多帧 ---- */
    w.findChild<QLineEdit *>(QStringLiteral("lineEdit_2"))->setText(QStringLiteral("100"));
    QCheckBox *autoBox = w.findChild<QCheckBox *>(QStringLiteral("checkBox_4"));
    autoBox->setChecked(true);                       // 勾选自动发送
    QTimer *autoTimer = w.findChild<QTimer *>(QStringLiteral("autoSendTimer"));
    if (!autoTimer->isActive()) {                    // 定时器没起来
        *report = QStringLiteral("勾选自动发送后定时器未启动");
        peer.close();
        return false;
    }

    QElapsedTimer timer;
    timer.start();
    QByteArray autoGot;
    while (timer.elapsed() < 600) {                  // 跑 600ms
        QCoreApplication::processEvents(QEventLoop::AllEvents, 10);
        autoGot += peer.readAll();
    }
    autoBox->setChecked(false);                      // 取消勾选
    if (autoTimer->isActive()) {                     // 定时器没停
        *report = QStringLiteral("取消自动发送后定时器仍在运行");
        peer.close();
        return false;
    }
    if (autoGot.size() < 6) {                        // 至少 2 帧（每帧 3 字节）
        *report = QStringLiteral("自动发送 600ms 内对端只收到 %1 字节").arg(autoGot.size());
        peer.close();
        return false;
    }

    /* ---- 关闭串口：按钮与控件状态必须复位 ---- */
    openBtn->click();
    if (mgr->isOpen()) {                             // 还开着
        *report = QStringLiteral("点击“关闭串口”后串口仍处于打开状态");
        peer.close();
        return false;
    }
    if (openBtn->text() != QStringLiteral("打开串口")) {
        *report = QStringLiteral("关闭后按钮文字未复位");
        peer.close();
        return false;
    }

    peer.close();                                    // 关闭对端
    return true;                                     // 成功
}

/* 回环总入口：portA 必填；portB 为空表示自环（TX-RX 短接） */
static bool runLoopback(const QString &portA, const QString &portB, QString *report)
{
    QString a = portA;                               // 被测端口
    QString b = portB;                               // 对端端口

    if (a.isEmpty()) {                               // 没指定端口 → 自动挑两个
        const QStringList ports = SerialPortManager::availablePortNames();
        if (ports.size() < 2) {
            *report = QStringLiteral("当前可用串口不足 2 个（%1 个），无法自动做回环测试。\n"
                                     "请用 --port-a/--port-b 指定，或接上 CH340 并短接 TX-RX 做单口自环。")
                          .arg(ports.size());
            return false;
        }
        a = ports.at(0);
        b = ports.at(1);
    }

    QString step;                                    // 当前步骤说明
    if (!deviceLoopback(a, b, &step)) {              // 设备层回环
        *report = QStringLiteral("[设备层回环失败] %1").arg(step);
        return false;
    }

    if (b.isEmpty()) {                               // 自环模式没有对端，界面端到端跳过
        *report = QStringLiteral("[通过] 设备层自环（%1）收发一致").arg(a);
        return true;
    }

    if (!widgetEndToEnd(a, b, &step)) {              // 界面层端到端
        *report = QStringLiteral("[界面端到端失败] %1").arg(step);
        return false;
    }

    *report = QStringLiteral("[通过] 设备层回环 + 界面端到端（%1 ↔ %2）：打开/发送/自动发送/关闭全部正常").arg(a, b);
    return true;                                     // 全部通过
}

/* =====================================================================
 * 测试用例
 * ===================================================================== */
class SelfTest : public QObject
{
    Q_OBJECT

private slots:
    /* ---------- A. 纯逻辑 ---------- */
    void hexParseValid();                            // 合法 HEX：空格/无分隔/大小写/0x/全角空格
    void hexParseInvalid();                          // 非法 HEX：奇数/非法字符/只有前缀
    void hexRoundTrip();                             // 字节 → 文本 → 字节
    void paramMapping();                             // 波特率/数据位/停止位/校验位/流控映射

    /* ---------- B. 界面层 ---------- */
    void configFromUi();                             // 界面下拉框 → 配置结构体
    void sendPayloadAscii();                         // ASCII 组包 + 发送新行
    void sendPayloadHex();                           // HEX 组包
    void sendPayloadInvalid();                       // 非法输入不许静默发送
    void receiveAsciiBasic();                        // ASCII 接收显示
    void receiveHexBasic();                          // HEX 接收显示（16 字节换行）
    void receiveSplitData();                         // 半包/汉字被拆两批
    void receiveTimestamp();                         // 日志模式时间戳
    void receiveStopDisplay();                       // 停止显示：只停显示，不停计数/日志
    void receiveCountersAndReset();                  // 接收计数与清零
    void receiveHighVolume();                        // 大量数据：计数不丢、显示有上限
    void portComboUpdate();                          // 端口列表去重/保留选择/拔出更新
    void logExportText();                            // 导出 txt
    void logExportCsv();                             // 导出 CSV
    void quickCommandsSaveLoad();                    // 快捷指令保存/载入
    void runtimeErrorResetsUi();                     // 串口异常后界面复位
    void autoSendRefusedWhenClosed();                // 串口未打开不许开自动发送
    void autoSendInvalidInterval();                  // 周期输入校验
    void autoSendStopRestoresUi();                   // 停止自动发送后控件恢复

    /* ---------- C. 设备层错误路径 ---------- */
    void openNonexistentPort();                      // 不存在的串口/非法参数

    /* ---------- D. 真实串口（可选） ---------- */
    void loopbackAuto();                             // 有两个以上串口时自动跑回环
};

/* ---------- A. 纯逻辑 ---------- */

void SelfTest::hexParseValid()
{
    bool ok = false;
    QString err;

    QByteArray b = SerialPortManager::hexTextToBytes(QStringLiteral("01 02 03"), &ok, &err);
    QVERIFY2(ok, qPrintable(err));
    QCOMPARE(b, QByteArray::fromHex("010203"));      // 三个字节，不是字符串
    QCOMPARE(b.size(), 3);

    b = SerialPortManager::hexTextToBytes(QStringLiteral("010203"), &ok, &err); // 无分隔符
    QVERIFY2(ok, qPrintable(err));
    QCOMPARE(b, QByteArray::fromHex("010203"));

    b = SerialPortManager::hexTextToBytes(QStringLiteral("aa BB"), &ok, &err);   // 大小写混合
    QVERIFY2(ok, qPrintable(err));
    QCOMPARE(b, QByteArray::fromHex("AABB"));

    b = SerialPortManager::hexTextToBytes(QStringLiteral("0xAA,0x01;0x02"), &ok, &err); // 0x 前缀 + 逗号分号
    QVERIFY2(ok, qPrintable(err));
    QCOMPARE(b, QByteArray::fromHex("AA0102"));

    const QString wideSpace = QStringLiteral("01") + QChar(0x3000) + QStringLiteral("02"); // 全角空格
    b = SerialPortManager::hexTextToBytes(wideSpace, &ok, &err);
    QVERIFY2(ok, qPrintable(err));
    QCOMPARE(b, QByteArray::fromHex("0102"));

    b = SerialPortManager::hexTextToBytes(QStringLiteral("  \t\r\n "), &ok, &err); // 只有空白
    QVERIFY2(ok, qPrintable(err));
    QVERIFY(b.isEmpty());                            // 合法但没有数据
}

void SelfTest::hexParseInvalid()
{
    bool ok = true;
    QString err;

    QByteArray b = SerialPortManager::hexTextToBytes(QStringLiteral("01 0"), &ok, &err); // 奇数个
    QVERIFY(!ok);
    QVERIFY(b.isEmpty());
    QVERIFY2(err.contains(QStringLiteral("奇数")), qPrintable(err));

    b = SerialPortManager::hexTextToBytes(QStringLiteral("0G"), &ok, &err);        // 非法字符
    QVERIFY(!ok);
    QVERIFY(b.isEmpty());
    QVERIFY2(err.contains(QStringLiteral("非法字符")), qPrintable(err));

    b = SerialPortManager::hexTextToBytes(QStringLiteral("0x"), &ok, &err);         // 只有前缀
    QVERIFY(!ok);
    QVERIFY(!err.isEmpty());

    b = SerialPortManager::hexTextToBytes(QStringLiteral("01 02 0x0G"), &ok, &err);
    QVERIFY(!ok);

    b = SerialPortManager::hexTextToBytes(QStringLiteral("A0x1"), &ok, &err);       // 0x 出现在中间
    QVERIFY(!ok);                                    // 不能被静默删掉而变成合法数据

    b = SerialPortManager::hexTextToBytes(QStringLiteral("01 02 0"), &ok, &err);    // 结尾落单
    QVERIFY(!ok);
}

void SelfTest::hexRoundTrip()
{
    const QByteArray data = QByteArray::fromHex("00FF1A2B");
    QCOMPARE(SerialPortManager::bytesToHexText(data), QStringLiteral("00 FF 1A 2B"));

    bool ok = false;
    QCOMPARE(SerialPortManager::hexTextToBytes(SerialPortManager::bytesToHexText(data), &ok), data);
    QVERIFY(ok);

    QVERIFY(SerialPortManager::bytesToHexText(QByteArray()).isEmpty());
}

void SelfTest::paramMapping()
{
    /* 校验位：无→NoParity，奇→OddParity，偶→EvenParity（需求里点名的关键映射） */
    QCOMPARE(SerialPortManager::parityFromText(QStringLiteral("无")), QSerialPort::NoParity);
    QCOMPARE(SerialPortManager::parityFromText(QStringLiteral("奇")), QSerialPort::OddParity);
    QCOMPARE(SerialPortManager::parityFromText(QStringLiteral("偶")), QSerialPort::EvenParity);

    /* 数据位 */
    QCOMPARE(SerialPortManager::dataBitsFromText(QStringLiteral("5")), QSerialPort::Data5);
    QCOMPARE(SerialPortManager::dataBitsFromText(QStringLiteral("6")), QSerialPort::Data6);
    QCOMPARE(SerialPortManager::dataBitsFromText(QStringLiteral("7")), QSerialPort::Data7);
    QCOMPARE(SerialPortManager::dataBitsFromText(QStringLiteral("8")), QSerialPort::Data8);

    /* 停止位 */
    QCOMPARE(SerialPortManager::stopBitsFromText(QStringLiteral("1")), QSerialPort::OneStop);
    QCOMPARE(SerialPortManager::stopBitsFromText(QStringLiteral("2")), QSerialPort::TwoStop);
    QCOMPARE(SerialPortManager::stopBitsFromText(QStringLiteral("1.5")), QSerialPort::OneAndHalfStop);

    /* 流控制 */
    QCOMPARE(SerialPortManager::flowControlFromText(QStringLiteral("无")), QSerialPort::NoFlowControl);
    QCOMPARE(SerialPortManager::flowControlFromText(QStringLiteral("硬件(RTS/CTS)")), QSerialPort::HardwareControl);
    QCOMPARE(SerialPortManager::flowControlFromText(QStringLiteral("软件(XON/XOFF)")), QSerialPort::SoftwareControl);

    /* 波特率 */
    bool ok = false;
    QCOMPARE(SerialPortManager::baudRateFromText(QStringLiteral("115200"), &ok), qint32(115200));
    QVERIFY(ok);
    QCOMPARE(SerialPortManager::baudRateFromText(QStringLiteral("  9600 "), &ok), qint32(9600));
    QVERIFY(ok);
    QCOMPARE(SerialPortManager::baudRateFromText(QStringLiteral("250000"), &ok), qint32(250000));
    QVERIFY(ok);
    SerialPortManager::baudRateFromText(QStringLiteral("abc"), &ok);
    QVERIFY(!ok);
    SerialPortManager::baudRateFromText(QStringLiteral("0"), &ok);
    QVERIFY(!ok);
    SerialPortManager::baudRateFromText(QStringLiteral("-5"), &ok);
    QVERIFY(!ok);
    SerialPortManager::baudRateFromText(QString(), &ok);
    QVERIFY(!ok);

    /* 配置描述串 */
    SerialPortManager::Config c;
    c.portName = QStringLiteral("COM3");
    c.baudRate = 9600;
    QCOMPARE(SerialPortManager::describeConfig(c), QStringLiteral("COM3 9600 8N1 无流控"));

    c.dataBits = QSerialPort::Data7;
    c.parity = QSerialPort::OddParity;
    c.stopBits = QSerialPort::TwoStop;
    c.flowControl = QSerialPort::HardwareControl;
    QCOMPARE(SerialPortManager::describeConfig(c), QStringLiteral("COM3 9600 7O2 硬件流控"));
}

/* ---------- B. 界面层 ---------- */

void SelfTest::configFromUi()
{
    Widget w;
    stopAllTimers(w);

    QComboBox *port   = w.findChild<QComboBox *>(QStringLiteral("comboBox"));
    QComboBox *baud   = w.findChild<QComboBox *>(QStringLiteral("comboBox_2"));
    QComboBox *data   = w.findChild<QComboBox *>(QStringLiteral("comboBox_3"));
    QComboBox *stop   = w.findChild<QComboBox *>(QStringLiteral("comboBox_4"));
    QComboBox *parity = w.findChild<QComboBox *>(QStringLiteral("comboBox_5"));
    QComboBox *flow   = w.findChild<QComboBox *>(QStringLiteral("comboBox_flow"));
    QVERIFY(port && baud && data && stop && parity && flow);

    /* 测试机可能一个串口都没有，这里手动塞一个端口名验证映射 */
    w.updatePortCombo({ QStringLiteral("COM_TEST") });

    baud->setCurrentText(QStringLiteral("115200"));
    data->setCurrentText(QStringLiteral("7"));
    stop->setCurrentText(QStringLiteral("2"));
    parity->setCurrentText(QStringLiteral("奇"));
    flow->setCurrentText(QStringLiteral("硬件(RTS/CTS)"));

    SerialPortManager::Config cfg = w.currentConfig();
    QCOMPARE(cfg.portName, QStringLiteral("COM_TEST"));
    QCOMPARE(cfg.baudRate, qint32(115200));
    QCOMPARE(cfg.dataBits, QSerialPort::Data7);
    QCOMPARE(cfg.stopBits, QSerialPort::TwoStop);
    QCOMPARE(cfg.parity, QSerialPort::OddParity);        // 奇 → OddParity
    QCOMPARE(cfg.flowControl, QSerialPort::HardwareControl);

    parity->setCurrentText(QStringLiteral("偶"));
    QCOMPARE(w.currentConfig().parity, QSerialPort::EvenParity);   // 偶 → EvenParity

    parity->setCurrentText(QStringLiteral("无"));
    QCOMPARE(w.currentConfig().parity, QSerialPort::NoParity);     // 无 → NoParity

    /* 非法波特率：映射成 0，打开前会被拦下 */
    baud->setCurrentText(QStringLiteral("abc"));
    QCOMPARE(w.currentConfig().baudRate, qint32(0));
}

void SelfTest::sendPayloadAscii()
{
    Widget w;
    stopAllTimers(w);

    QRadioButton *ascii = w.findChild<QRadioButton *>(QStringLiteral("radioButton_3"));
    QCheckBox *newLine  = w.findChild<QCheckBox *>(QStringLiteral("checkBox_3"));
    QVERIFY(ascii && newLine);
    ascii->setChecked(true);                        // 发送 ASCII

    QByteArray payload;
    QString echo, error;

    QVERIFY(w.buildSendPayload(QStringLiteral("hello"), &payload, &echo, &error));
    QCOMPARE(payload, QByteArray("hello"));
    QCOMPARE(echo, QStringLiteral("hello"));

    newLine->setChecked(true);                      // 发送新行
    QVERIFY(w.buildSendPayload(QStringLiteral("hello"), &payload, &echo, &error));
    QCOMPARE(payload, QByteArray("hello\r\n"));     // 末尾多出回车换行

    QVERIFY(w.buildSendPayload(QString(), &payload, &echo, &error)); // 空输入合法
    QVERIFY(payload.isEmpty());                     // 但没有字节
}

void SelfTest::sendPayloadHex()
{
    Widget w;
    stopAllTimers(w);

    QRadioButton *hex = w.findChild<QRadioButton *>(QStringLiteral("radioButton_4"));
    QVERIFY(hex);
    hex->setChecked(true);                          // 发送 HEX

    QByteArray payload;
    QString echo, error;

    /* 需求里的核心例子：输入 "01 02 03" 必须发出 3 个字节 0x01 0x02 0x03 */
    QVERIFY2(w.buildSendPayload(QStringLiteral("01 02 03"), &payload, &echo, &error),
             qPrintable(error));
    QCOMPARE(payload, QByteArray::fromHex("010203"));
    QCOMPARE(payload.size(), 3);
    QCOMPARE(echo, QStringLiteral("01 02 03"));
}

void SelfTest::sendPayloadInvalid()
{
    Widget w;
    stopAllTimers(w);

    w.findChild<QRadioButton *>(QStringLiteral("radioButton_4"))->setChecked(true);

    QByteArray payload;
    QString echo, error;

    QVERIFY(!w.buildSendPayload(QStringLiteral("01 0"), &payload, &echo, &error)); // 奇数
    QVERIFY(payload.isEmpty());
    QVERIFY(!error.isEmpty());

    QVERIFY(!w.buildSendPayload(QStringLiteral("ZZ"), &payload, &echo, &error));   // 非法字符
    QVERIFY(payload.isEmpty());
    QVERIFY(!error.isEmpty());
}

void SelfTest::receiveAsciiBasic()
{
    Widget w;
    stopAllTimers(w);

    feed(w, QByteArray("hello\n"));
    w.flushDisplay();
    QCOMPARE(displayText(w), QStringLiteral("hello\n"));

    feed(w, QByteArray("world\n"));
    w.flushDisplay();
    QCOMPARE(displayText(w), QStringLiteral("hello\nworld\n"));

    QCOMPARE(w.receivedBytes(), qint64(12));        // 12 个字节一个不少
}

void SelfTest::receiveHexBasic()
{
    Widget w;
    stopAllTimers(w);

    w.findChild<QRadioButton *>(QStringLiteral("radioButton_2"))->setChecked(true); // 接收 HEX

    feed(w, QByteArray::fromHex("0102AA"));
    w.flushDisplay();
    QCOMPARE(displayText(w), QStringLiteral("01 02 AA ")); // 3 个字节不换行

    feed(w, QByteArray::fromHex("000102030405060708090A0B0C")); // 再 13 字节 → 满 16
    w.flushDisplay();
    QVERIFY2(displayText(w).endsWith(QStringLiteral("0B 0C \n")), qPrintable(displayText(w)));

    feed(w, QByteArray::fromHex("0D"));
    w.flushDisplay();
    QVERIFY(displayText(w).endsWith(QStringLiteral("0D ")));  // 换行后继续

    QCOMPARE(w.receivedBytes(), qint64(17));
}

void SelfTest::receiveSplitData()
{
    /* 1) 一行数据被拆成两批：必须显示成一行，不能变成两行 */
    Widget w;
    stopAllTimers(w);

    feed(w, QByteArray("abc"));
    feed(w, QByteArray("def\n"));
    w.flushDisplay();
    QCOMPARE(displayText(w), QStringLiteral("abcdef\n"));
    QCOMPARE(w.receivedBytes(), qint64(7));

    /* 2) 一个汉字被拆成两批：不能提前显示成乱码 */
    Widget w2;
    stopAllTimers(w2);

    const QString original = QStringLiteral("中文");
    const QByteArray encoded = original.toLocal8Bit();
    QVERIFY(encoded.size() >= 2);

    feed(w2, encoded.left(1));                      // 只有首字节
    w2.flushDisplay();
    QVERIFY2(displayText(w2).isEmpty(), "不完整的字符不应提前显示");

    feed(w2, encoded.mid(1));                       // 补齐
    w2.flushDisplay();
    QCOMPARE(displayText(w2), original);
    QCOMPARE(w2.receivedBytes(), qint64(encoded.size()));
}

void SelfTest::receiveTimestamp()
{
    Widget w;
    stopAllTimers(w);

    w.findChild<QCheckBox *>(QStringLiteral("checkBox_2"))->setChecked(true); // 日志模式

    feed(w, QByteArray("abc\n"));
    w.flushDisplay();

    const QString text = displayText(w);
    const QRegularExpression re(QStringLiteral("^\\[\\d{2}:\\d{2}:\\d{2}\\.\\d{3}\\] abc\\n$"));
    QVERIFY2(re.match(text).hasMatch(), qPrintable(text));

    feed(w, QByteArray("def\n"));
    w.flushDisplay();
    const QString text2 = displayText(w);
    QVERIFY2(text2.contains(QStringLiteral("] def")), qPrintable(text2));
    QCOMPARE(text2.count(QLatin1Char('[')), 2);     // 两行各一个时间戳
}

void SelfTest::receiveStopDisplay()
{
    Widget w;
    stopAllTimers(w);

    QCheckBox *stopBox = w.findChild<QCheckBox *>(QStringLiteral("checkBox"));
    QVERIFY(stopBox);
    stopBox->setChecked(true);                      // 停止显示

    feed(w, QByteArray("hidden\n"));
    w.flushDisplay();
    QVERIFY(displayText(w).isEmpty());              // 显示区没有内容
    QCOMPARE(w.receivedBytes(), qint64(7));         // 但计数照常
    QCOMPARE(w.logRecordCount(), 1);                // 日志也照常

    stopBox->setChecked(false);                     // 恢复显示
    feed(w, QByteArray("shown\n"));
    w.flushDisplay();
    QCOMPARE(displayText(w), QStringLiteral("shown\n"));
}

void SelfTest::receiveCountersAndReset()
{
    Widget w;
    stopAllTimers(w);

    QCOMPARE(w.receivedBytes(), qint64(0));
    QCOMPARE(w.sentBytes(), qint64(0));

    feed(w, QByteArray(100, 'x'));
    feed(w, QByteArray(23, 'y'));
    w.flushDisplay();
    QCOMPARE(w.receivedBytes(), qint64(123));

    QLabel *rxLabel = w.findChild<QLabel *>(QStringLiteral("label_rx"));
    QVERIFY(rxLabel && rxLabel->text().contains(QStringLiteral("123")));

    w.findChild<QPushButton *>(QStringLiteral("pushButton_resetCount"))->click(); // 清零
    QCOMPARE(w.receivedBytes(), qint64(0));
    QCOMPARE(w.sentBytes(), qint64(0));
    QVERIFY(rxLabel->text().contains(QStringLiteral("0")));
}

void SelfTest::receiveHighVolume()
{
    Widget w;
    stopAllTimers(w);

    const int chunk = 1024;                         // 每批 1KB
    const int rounds = 8000;                        // 共 8MB、8000 行
    QByteArray block(chunk, 'A');
    block[chunk - 1] = '\n';                        // 每批以换行结尾

    QElapsedTimer timer;
    timer.start();
    for (int i = 0; i < rounds; ++i) {
        feed(w, block);
        w.flushDisplay();                           // 相当于 50ms 定时器到点
    }
    const qint64 elapsed = timer.elapsed();

    QCOMPARE(w.receivedBytes(), qint64(chunk) * rounds); // 一个字节都不少

    QTextEdit *recv = w.findChild<QTextEdit *>(QStringLiteral("textEdit"));
    const int blocks = recv->document()->blockCount();
    QVERIFY2(blocks <= 5001, qPrintable(QStringLiteral("显示缓存超过上限：%1").arg(blocks)));

    QVERIFY(w.logRecordCount() <= 20000);           // 日志条数有上限

    qInfo() << "高吞吐接收" << (qint64(chunk) * rounds) / 1024 << "KB 耗时" << elapsed
            << "ms，接收区块数" << blocks << "，日志记录" << w.logRecordCount() << "条";
}

void SelfTest::portComboUpdate()
{
    Widget w;
    stopAllTimers(w);

    QComboBox *port = w.findChild<QComboBox *>(QStringLiteral("comboBox"));
    QVERIFY(port);

    /* 首次填充 + 去重 */
    QVERIFY(w.updatePortCombo({ QStringLiteral("COM3"), QStringLiteral("COM1"), QStringLiteral("COM3") }));
    QCOMPARE(port->count(), 2);

    /* 内容完全相同 → 不重建 */
    QVERIFY(!w.updatePortCombo({ QStringLiteral("COM3"), QStringLiteral("COM1") }));
    QCOMPARE(port->count(), 2);

    /* 新增端口：原选择必须保留 */
    port->setCurrentIndex(1);                       // 选中 COM1
    QVERIFY(w.updatePortCombo({ QStringLiteral("COM1"), QStringLiteral("COM3"), QStringLiteral("COM7") }));
    QCOMPARE(port->count(), 3);
    QCOMPARE(port->currentText(), QStringLiteral("COM1"));

    /* 端口被拔掉：列表更新 */
    QVERIFY(w.updatePortCombo({ QStringLiteral("COM3") }));
    QCOMPARE(port->count(), 1);

    /* 全部拔掉 */
    QVERIFY(w.updatePortCombo({}));
    QCOMPARE(port->count(), 0);
}

void SelfTest::logExportText()
{
    Widget w;
    stopAllTimers(w);

    feed(w, QByteArray("hello\n"));

    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString path = dir.filePath(QStringLiteral("log.txt"));

    QString error;
    QVERIFY2(w.exportLogToText(path, &error), qPrintable(error));
    QVERIFY(QFileInfo::exists(path));

    QFile file(path);
    QVERIFY(file.open(QIODevice::ReadOnly | QIODevice::Text));
    const QString content = QString::fromUtf8(file.readAll());
    QVERIFY2(content.contains(QStringLiteral("RX")), qPrintable(content));
    QVERIFY2(content.contains(QStringLiteral("hello")), qPrintable(content));
}

void SelfTest::logExportCsv()
{
    Widget w;
    stopAllTimers(w);

    feed(w, QByteArray("A,B\n"));                   // 含逗号和换行，用来检验转义

    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString path = dir.filePath(QStringLiteral("log.csv"));

    QString error;
    QVERIFY2(w.exportLogToCsv(path, &error), qPrintable(error));

    QFile file(path);
    QVERIFY(file.open(QIODevice::ReadOnly | QIODevice::Text));
    const QString content = QString::fromUtf8(file.readAll());

    QVERIFY2(content.contains(QStringLiteral("时间,方向,字节数,ASCII,HEX")), qPrintable(content)); // 表头
    QVERIFY2(content.contains(QStringLiteral("\"A,B\\n\"")), qPrintable(content));   // 逗号保留、换行转义
    QVERIFY2(content.contains(QStringLiteral("41 2C 42 0A")), qPrintable(content));  // HEX 列
    QCOMPARE(content.count(QLatin1Char('\n')), 2);  // 表头 + 1 条记录
}

void SelfTest::quickCommandsSaveLoad()
{
    Widget w;
    stopAllTimers(w);

    QListWidget *list = w.findChild<QListWidget *>(QStringLiteral("quickList"));
    QVERIFY(list);
    list->clear();
    list->addItem(QStringLiteral("AT"));
    list->addItem(QStringLiteral("01 02 03"));

    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString path = dir.filePath(QStringLiteral("quick.json"));

    QString error;
    QVERIFY2(w.saveQuickCommands(path, &error), qPrintable(error));
    QVERIFY(QFileInfo::exists(path));

    list->clear();
    QCOMPARE(list->count(), 0);

    QVERIFY2(w.loadQuickCommands(path, &error), qPrintable(error));
    QCOMPARE(list->count(), 2);
    QCOMPARE(list->item(0)->text(), QStringLiteral("AT"));
    QCOMPARE(list->item(1)->text(), QStringLiteral("01 02 03"));

    /* 坏文件必须报错而不是崩溃 */
    const QString badPath = dir.filePath(QStringLiteral("bad.json"));
    QFile bad(badPath);
    QVERIFY(bad.open(QIODevice::WriteOnly | QIODevice::Text));
    bad.write("这不是 JSON");
    bad.close();
    QVERIFY(!w.loadQuickCommands(badPath, &error));
    QVERIFY(!error.isEmpty());
}

void SelfTest::runtimeErrorResetsUi()
{
    Widget w;
    stopAllTimers(w);

    SerialPortManager *mgr = w.findChild<SerialPortManager *>(QStringLiteral("serialManager"));
    QVERIFY(mgr);

    QPushButton *openBtn = w.findChild<QPushButton *>(QStringLiteral("pushButton"));
    QComboBox *port = w.findChild<QComboBox *>(QStringLiteral("comboBox"));

    /* 先把界面摆成"已打开"的样子 */
    openBtn->setText(QStringLiteral("关闭串口"));
    port->setEnabled(false);

    /* 模拟设备层上报"设备被拔出"（弹窗会被 DialogCloser 自动关掉） */
    QVERIFY(QMetaObject::invokeMethod(mgr, "runtimeError", Qt::DirectConnection,
                                      Q_ARG(QString, QStringLiteral("测试：设备被拔出"))));

    QCOMPARE(openBtn->text(), QStringLiteral("打开串口"));
    QVERIFY(port->isEnabled());
    QVERIFY(w.findChild<QLabel *>(QStringLiteral("label_status"))->text().contains(QStringLiteral("未连接")));
}

void SelfTest::autoSendRefusedWhenClosed()
{
    Widget w;
    stopAllTimers(w);

    QCheckBox *autoBox = w.findChild<QCheckBox *>(QStringLiteral("checkBox_4"));
    QTimer *timer = w.findChild<QTimer *>(QStringLiteral("autoSendTimer"));
    QVERIFY(autoBox && timer);
    QVERIFY(!timer->isActive());

    autoBox->setChecked(true);                      // 串口没开 → 必须被拒绝
    QVERIFY(!autoBox->isChecked());                 // 勾选被回退
    QVERIFY(!timer->isActive());                    // 定时器没有启动（否则会空转弹窗）
}

void SelfTest::autoSendInvalidInterval()
{
    Widget w;
    stopAllTimers(w);

    QCheckBox *autoBox = w.findChild<QCheckBox *>(QStringLiteral("checkBox_4"));
    QLineEdit *period  = w.findChild<QLineEdit *>(QStringLiteral("lineEdit_2"));
    QTimer *timer      = w.findChild<QTimer *>(QStringLiteral("autoSendTimer"));
    QVERIFY(autoBox && period && timer);

    /* 周期输入框必须装有限制范围的整数校验器 */
    const QIntValidator *validator = qobject_cast<const QIntValidator *>(period->validator());
    QVERIFY(validator);
    QCOMPARE(validator->bottom(), 1);
    QCOMPARE(validator->top(), 3600000);

    /* 周期非法时也不许启动定时器 */
    period->setText(QStringLiteral("0"));
    autoBox->setChecked(true);
    QVERIFY(!autoBox->isChecked());
    QVERIFY(!timer->isActive());
}

void SelfTest::autoSendStopRestoresUi()
{
    Widget w;
    stopAllTimers(w);

    QCheckBox *autoBox = w.findChild<QCheckBox *>(QStringLiteral("checkBox_4"));
    QLineEdit *period  = w.findChild<QLineEdit *>(QStringLiteral("lineEdit_2"));
    QPushButton *sendBtn = w.findChild<QPushButton *>(QStringLiteral("pushButton_2"));
    QVERIFY(autoBox && period && sendBtn);

    /* 模拟"自动发送运行中"的控件状态 */
    period->setEnabled(false);
    sendBtn->setEnabled(false);

    autoBox->setChecked(true);                      // 会被拒绝 → 内部回退勾选
    QVERIFY(!autoBox->isChecked());
    QVERIFY(period->isEnabled());                   // 周期输入框恢复可用
    QVERIFY(sendBtn->isEnabled());                  // 手动发送按钮恢复可用
}

/* ---------- C. 设备层错误路径 ---------- */

void SelfTest::openNonexistentPort()
{
    SerialPortManager mgr;

    SerialPortManager::Config cfg;
    cfg.portName = QStringLiteral("COM_DOES_NOT_EXIST_999");
    cfg.baudRate = 9600;

    QString error;
    QVERIFY(!mgr.openPort(cfg, &error));            // 打开必须失败
    QVERIFY(!error.isEmpty());                      // 必须给出原因
    QVERIFY(!mgr.isOpen());                         // 状态必须是未打开
    QCOMPARE(mgr.sendBytes(QByteArray("x")), qint64(-1)); // 未打开不能发送

    SerialPortManager::Config bad;
    bad.portName = QString();                       // 没选端口
    QVERIFY(!mgr.openPort(bad, &error));
    QVERIFY(!error.isEmpty());

    bad.portName = QStringLiteral("COM1");
    bad.baudRate = 0;                               // 波特率非法
    QVERIFY(!mgr.openPort(bad, &error));
    QVERIFY(!error.isEmpty());
}

/* ---------- D. 真实串口（可选） ---------- */

void SelfTest::loopbackAuto()
{
    const QStringList ports = SerialPortManager::availablePortNames();
    if (ports.size() < 2) {
        QSKIP("当前可用串口不足 2 个，跳过真实回环测试。"
              "接上两个串口（或安装 com0com 虚拟串口对）后重跑即可；"
              "单口自环请用 --loopback --port-a=COMx（TX-RX 短接）。");
    }

    QString report;
    const bool ok = runLoopback(ports.at(0), ports.at(1), &report);
    QVERIFY2(ok, qPrintable(report));
    qInfo().noquote() << report;
}

/* =====================================================================
 * 入口
 * ===================================================================== */
int main(int argc, char *argv[])
{
    /* 关掉输出缓冲：万一进程异常退出，也能看到已经打印的测试结果 */
    setvbuf(stdout, nullptr, _IONBF, 0);              // stdout 不缓冲
    setvbuf(stderr, nullptr, _IONBF, 0);              // stderr 不缓冲

    qputenv("QT_QPA_PLATFORM", "offscreen");         // 没有显示器的环境也能跑

    QApplication app(argc, argv);                   // 界面测试需要 QApplication
    fprintf(stderr, "[selftest] QApplication 初始化完成\n");

    QString portA;                                  // --port-a=COMx
    QString portB;                                  // --port-b=COMy
    bool loopback = false;                           // --loopback
    QStringList rest;                                // 传给 QTest 的其它参数

    for (int i = 1; i < argc; ++i) {                // 解析命令行
        const QString arg = QString::fromLocal8Bit(argv[i]);
        if (arg == QLatin1String("--loopback"))
            loopback = true;
        else if (arg.startsWith(QLatin1String("--port-a=")))
            portA = arg.mid(9);
        else if (arg.startsWith(QLatin1String("--port-b=")))
            portB = arg.mid(9);
        else
            rest << arg;
    }

    if (loopback) {                                  // 只跑回环测试
        QString report;
        const bool ok = runLoopback(portA, portB, &report);
        QTextStream(stdout) << report << Qt::endl;
        return ok ? 0 : 1;
    }

    DialogCloser closer;                             // 全程自动关弹窗，避免测试卡死
    SelfTest test;                                   // 测试对象

    /* 【实测踩坑】Qt 6.12 + Windows 下，QTest 默认的纯文本结果不会出现在
     * 被重定向的标准输出里（直接开控制台能看到，重定向到文件/管道就丢）。
     * 为了让结果在任何环境下都看得到，这里统一让 QTest 把结果写进文件，
     * 再由本程序原样打印到标准输出；用户自己传了 -o 就不插手。 */
    const QString logPath = QCoreApplication::applicationDirPath()
                            + QStringLiteral("/urat_selftest_result.txt"); // 结果文件路径
    bool userHasOutput = false;                      // 用户是否自己指定了 -o
    for (const QString &a : rest) {                  // 逐个检查参数
        if (a == QLatin1String("-o") || a.startsWith(QLatin1String("-o=")))
            userHasOutput = true;                    // 找到了，不重复指定
    }
    if (!userHasOutput) {                            // 用户没指定
        QFile::remove(logPath);                      // 先删掉上次的结果，避免读到旧文件
        rest << QStringLiteral("-o") << (logPath + QStringLiteral(",txt")); // 让 QTest 写文件
    }

    /* QTest 的 argv 第 0 个元素必须是程序名，这里重新拼一份 */
    QVector<QByteArray> argStore;                    // 保存参数字符串
    argStore.append(QByteArray(argv[0]));            // 程序名
    for (const QString &a : rest)                    // 其余参数
        argStore.append(a.toLocal8Bit());

    QVector<char *> argPtrs;                         // 指针数组
    argPtrs.reserve(argStore.size());                // 预分配
    for (QByteArray &b : argStore)                   // 逐个取指针
        argPtrs.append(b.data());

    fprintf(stderr, "[selftest] 开始执行测试用例，参数 %d 个\n", int(argPtrs.size()));
    const int rc = QTest::qExec(&test, argPtrs.size(), argPtrs.data()); // 执行全部用例

    if (!userHasOutput) {                            // 结果文件是我们让 QTest 写的
        QFile logFile(logPath);                      // 打开结果文件
        if (logFile.open(QIODevice::ReadOnly)) {     // 打开成功
            const QByteArray all = logFile.readAll(); // 全部读出来
            logFile.close();                         // 关掉文件
            fwrite(all.constData(), 1, static_cast<size_t>(all.size()), stdout); // 原样打印
            fflush(stdout);                          // 立刻刷出去
            /* 再补一行纯英文汇总，中文显示不正常的控制台里也能看懂结果 */
            const QList<QByteArray> lines = all.split('\n'); // 按行拆开
            for (const QByteArray &line : lines) {   // 逐行找 "Totals:"
                if (line.startsWith("Totals:")) {    // 找到了
                    fprintf(stderr, "[selftest] %s\n", line.constData());
                    break;                           // 只打印一次
                }
            }
        } else {                                     // 打不开（目录只读等）
            fprintf(stderr, "[selftest] 读取结果文件失败：%s\n", qPrintable(logPath));
        }
    }

    fprintf(stderr, "[selftest] 测试结束，返回码 %d，自动关闭弹窗 %d 次\n",
            rc, closer.closedCount());
    return rc;                                       // 0 表示全部通过
}

#include "main_test.moc"                             // moc 生成的元对象代码

