#include "widget.h"                                  // 本类声明
#include "ui_widget.h"                               // uic 根据 widget.ui 生成的界面代码
#include "waveformwidget.h"                          // 实时波形控件（Qt Charts）

#include <QTimer>                                    // 循环发送定时器
#include <QDateTime>                                 // 毫秒级时间戳
#include <QMessageBox>                               // 友好错误/提示弹窗
#include <QFileDialog>                               // 日志保存路径选择对话框
#include <QFile>                                     // 日志文件读写
#include <QTextStream>                               // 文本流写入（UTF-8）
#include <QIntValidator>                             // 发送周期输入框整数校验
#include <QTextCursor>                               // 控制接收区光标/滚动
#include <QCloseEvent>                               // 窗口关闭事件

Widget::Widget(QWidget *parent)
    : QWidget(parent)                                // 基类初始化
    , ui(new Ui::Widget)                             // 创建界面对象
{
    ui->setupUi(this);                               // 加载 widget.ui（内部完成 connectSlotsByName 自动连接）
    setWindowTitle(QStringLiteral("橙火串口调试助手")); // 项目标识：自定义窗口标题

    ui->textEdit->setReadOnly(true);                 // 接收区只读，防止误编辑
    ui->textEdit_2->setReadOnly(true);               // 发送记录区只读
    ui->textEdit->document()->setMaximumBlockCount(5000);  // 接收区最多 5000 行，长时间高速接收不撑爆内存
    ui->textEdit_2->document()->setMaximumBlockCount(2000);// 发送记录区最多 2000 行
    ui->comboBox_2->setCurrentText(QStringLiteral("9600")); // 默认波特率 9600（最常用）
    ui->lineEdit_2->setValidator(new QIntValidator(1, 3600000, this)); // 周期只允许 1ms~1h 的正整数

    /* ---------- 设备层：串口操作全部封装在 SerialPortManager ---------- */
    m_serial = new SerialPortManager(this);          // 创建设备层对象，this 为父对象
    connect(m_serial, &SerialPortManager::dataReceived,  // 设备层收到数据
            this, &Widget::onDataReceived);          // → 界面层显示/波形
    connect(m_serial, &SerialPortManager::runtimeError,  // 设备层运行中出错（如 USB 拔出）
            this, &Widget::onPortRuntimeError);      // → 界面层弹窗并复位

    /* ---------- 循环发送定时器：勾选时 start(周期)，取消时 stop ---------- */
    m_autoSendTimer = new QTimer(this);              // 创建定时器（原代码 3 个定时器精简为这 1 个）
    connect(m_autoSendTimer, &QTimer::timeout,       // 定时时间到
            this, &Widget::on_pushButton_2_clicked); // 复用发送按钮逻辑，保证手动/自动行为一致

    /* ---------- 实时波形页（Qt Charts 亮点功能） ---------- */
    m_waveform = new WaveformWidget(this);           // 创建波形控件
    ui->tabWidget->addTab(m_waveform, QStringLiteral("实时波形")); // 作为第二个 Tab 页加入

    /* 关键修复：构造时扫描一次串口即可。
     * 原代码用 0ms 间隔定时器不停 clear() 下拉框并试开每个端口，
     * 导致列表永远为空/选不中；现改为"启动扫一次 + 手动刷新按钮"。 */
    refreshPorts();                                  // 启动即枚举 COM 口，插上 CH340 打开软件就能看到
    setPortUiState(false);                           // 初始化为"未打开"状态的控件布局
}

Widget::~Widget()
{
    delete ui;                                       // 释放界面对象（串口/定时器/波形均有父对象，自动释放）
}

void Widget::closeEvent(QCloseEvent *event)
{
    m_serial->closePort();                           // 关窗前关闭串口，防止句柄残留导致下次打开"被占用"
    QWidget::closeEvent(event);                      // 交还基类完成正常关闭流程
}

void Widget::refreshPorts()
{
    const QString previous = ui->comboBox->currentText(); // 记住刷新前选中的端口，刷新后尽量恢复
    ui->comboBox->clear();                           // 清空旧列表（只在刷新瞬间清一次，不再周期性清空）

    const auto ports = SerialPortManager::availablePorts(); // 枚举系统可用串口（不试开，占用中的也列出）
    for (const QSerialPortInfo &info : ports) {      // 遍历每个串口
        ui->comboBox->addItem(info.portName());      // 下拉框显示 COM 号，如 "COM3"
        ui->comboBox->setItemData(ui->comboBox->count() - 1,
                                  info.description(), Qt::ToolTipRole); // 悬停提示芯片描述，如 "USB-SERIAL CH340"
    }

    const int prevIndex = ui->comboBox->findText(previous); // 查找原选择是否还在
    if (prevIndex >= 0)                              // 还在的话
        ui->comboBox->setCurrentIndex(prevIndex);    // 恢复原选择，避免刷新跳变
}

void Widget::setPortUiState(bool opened)
{
    ui->comboBox->setEnabled(!opened);               // 打开后锁定端口选择，防止运行中切端口
    ui->comboBox_2->setEnabled(!opened);             // 锁定波特率
    ui->comboBox_3->setEnabled(!opened);             // 锁定数据位
    ui->comboBox_4->setEnabled(!opened);             // 锁定停止位
    ui->comboBox_5->setEnabled(!opened);             // 锁定校验位
    ui->pushButton_refresh->setEnabled(!opened);     // 打开后禁用刷新按钮
    ui->pushButton->setText(opened ? QStringLiteral("关闭串口")   // 按钮文案随状态切换
                                   : QStringLiteral("打开串口"));
    if (!opened && ui->checkBox_4->isChecked())      // 关闭串口时若循环发送还在跑
        ui->checkBox_4->setChecked(false);           // 取消勾选（触发 toggled 槽自动停表）
}

SerialPortManager::Config Widget::currentConfig() const
{
    SerialPortManager::Config cfg;                   // 构造配置结构体（成员自带默认值）
    cfg.portName = ui->comboBox->currentText();      // 端口名取自下拉框当前项
    cfg.baudRate = ui->comboBox_2->currentText().toInt(); // 波特率直接转整数，支持任意值

    switch (ui->comboBox_3->currentText().toInt()) { // 数据位映射
    case 5: cfg.dataBits = QSerialPort::Data5; break;// 5 位
    case 6: cfg.dataBits = QSerialPort::Data6; break;// 6 位
    case 7: cfg.dataBits = QSerialPort::Data7; break;// 7 位
    default: cfg.dataBits = QSerialPort::Data8; break;// 默认/8 → 8 位
    }

    cfg.stopBits = (ui->comboBox_4->currentText() == QLatin1String("2"))
                       ? QSerialPort::TwoStop        // "2" → 2 停止位
                       : QSerialPort::OneStop;       // 其余 → 1 停止位

    /* 关键修复：校验位映射。原代码"奇"→EvenParity、"偶"→MarkParity，全部接错 */
    const QString parity = ui->comboBox_5->currentText(); // 读取校验位选项
    if (parity == QLatin1String("奇"))               // 奇校验
        cfg.parity = QSerialPort::OddParity;         // → OddParity（原代码错写成 EvenParity）
    else if (parity == QLatin1String("偶"))          // 偶校验
        cfg.parity = QSerialPort::EvenParity;        // → EvenParity（原代码错写成 MarkParity）
    else
        cfg.parity = QSerialPort::NoParity;          // "无" → 无校验

    return cfg;                                      // 返回组装好的配置
}

void Widget::on_pushButton_refresh_clicked()
{
    refreshPorts();                                  // "刷新端口"按钮：重新枚举一次 COM 口
}

void Widget::on_pushButton_clicked()
{
    if (m_serial->isOpen()) {                        // 当前已打开 → 本次点击是"关闭串口"
        m_serial->closePort();                       // 关闭串口
        setPortUiState(false);                       // 恢复未打开状态的控件
        return;                                      // 结束
    }

    if (ui->comboBox->currentText().isEmpty()) {     // 下拉框为空 = 系统没有可用串口
        QMessageBox::warning(this, QStringLiteral("提示"),
                             QStringLiteral("未检测到可用串口。\n请检查 USB 线与 CH340 驱动，插入后点击\"刷新端口\"。"));
        refreshPorts();                              // 顺手再扫一次
        return;                                      // 不继续打开流程
    }

    QString errorText;                               // 接收失败原因
    if (!m_serial->openPort(currentConfig(), &errorText)) { // 按界面配置打开串口
        QMessageBox::warning(this, QStringLiteral("打开串口失败"), errorText); // 友好弹窗：占用/拔出/权限
        refreshPorts();                              // 失败后刷新列表（端口可能已消失）
        return;                                      // 保持未打开状态
    }

    setPortUiState(true);                            // 打开成功：锁定配置区，按钮变"关闭串口"
}

void Widget::stopAutoSendIfNeeded()
{
    if (ui->checkBox_4->isChecked())                 // 若循环发送开启中
        ui->checkBox_4->setChecked(false);           // 先停掉，避免错误弹窗被定时器反复触发
}

void Widget::on_pushButton_2_clicked()
{
    if (!m_serial->isOpen()) {                       // 未打开串口就点发送
        stopAutoSendIfNeeded();                      // 停掉循环发送
        QMessageBox::warning(this, QStringLiteral("提示"), QStringLiteral("请先打开串口再发送数据。"));
        return;                                      // 结束
    }

    const QString text = ui->lineEdit->text();       // 读取发送输入框
    if (text.isEmpty())                              // 空内容
        return;                                      // 不发送

    QByteArray payload;                              // 真正写到串口的字节
    QString echo;                                    // 发送记录区的回显文本

    if (m_sendHex) {                                 // ---- HEX 发送 ----
        bool ok = false;                             // 格式校验结果
        payload = SerialPortManager::hexTextToBytes(text, &ok); // "AA BB 01" → 3 字节（关键修复：解析而非转字符串）
        if (!ok) {                                   // 含非法字符或长度为奇数
            stopAutoSendIfNeeded();                  // 停循环发送防弹窗轰炸
            QMessageBox::warning(this, QStringLiteral("HEX 格式错误"),
                                 QStringLiteral("请输入成对的十六进制字符，例如：AA 01 FF\n允许空格/逗号分隔，不允许其他字符。"));
            return;                                  // 不发送
        }
        echo = SerialPortManager::bytesToHexText(payload); // 回显规范化后的十六进制串
    } else {                                         // ---- ASCII 发送 ----
        QString toSend = text;                       // 拷贝待发送文本
        if (m_sendNewLine)                           // 勾选"发送新行"
            toSend += QStringLiteral("\r\n");        // 末尾追加回车换行（本次实现，替换原"未开发"弹窗）
        payload = toSend.toLocal8Bit();              // 中文 Windows 下按 GBK 编码，与接收端 fromLocal8Bit 对称
        echo = text;                                 // 回显原始输入
    }

    if (payload.isEmpty())                           // 解析后无有效字节（如 HEX 输入全为分隔符）
        return;                                      // 不发送

    if (m_serial->sendBytes(payload) < 0) {          // 写入串口失败
        stopAutoSendIfNeeded();                      // 停循环发送
        QMessageBox::warning(this, QStringLiteral("发送失败"), QStringLiteral("串口写入失败，请检查连接状态。"));
        return;                                      // 结束
    }

    ui->textEdit_2->append(echo);                    // 发送成功后在下方记录区回显一行
}

void Widget::onDataReceived(const QByteArray &data)
{
    m_waveform->feedData(data);                      // 原始数据先喂给波形页解析数字（不受"停止显示"影响）

    if (m_stopDisplay)                               // 勾选"停止显示"：只暂停接收区刷新
        return;                                      // 数据不丢，波形照常

    QString display;                                 // 本批数据的显示文本
    if (m_recvHex) {                                 // ---- HEX 显示 ----
        display = SerialPortManager::bytesToHexText(data); // 字节 → "AA BB 01"（关键修复：原代码方向写反）
    } else {                                         // ---- ASCII 显示 ----
        display = QString::fromLocal8Bit(data);      // 字节 → 本地编码文本（中文 GBK 正常显示）
        while (display.endsWith(QLatin1Char('\n')) || display.endsWith(QLatin1Char('\r')))
            display.chop(1);                         // 去掉末尾换行，避免 append 再补一行产生空行
        if (display.isEmpty())                       // 整包只有换行符
            return;                                  // 不显示空行
    }

    if (m_timestamp)                                 // 日志模式开启：
        display = QStringLiteral("[%1] ").arg(
                      QDateTime::currentDateTime().toString(QStringLiteral("hh:mm:ss.zzz"))) // 毫秒级时间戳
                  + display;                         // 前缀拼在数据前，如 "[14:03:22.481] 25.6"

    ui->textEdit->append(display);                   // 每批接收追加为一行（append 自动滚到底部）
    ui->textEdit->moveCursor(QTextCursor::End);      // 双保险：光标置底，保证自动滚屏
}

void Widget::onPortRuntimeError(const QString &message)
{
    setPortUiState(false);                           // 串口已被设备层关闭 → 界面复位为未打开状态
    QMessageBox::warning(this, QStringLiteral("串口异常"),
                         message + QStringLiteral("\n\n串口已自动关闭，重新插拔设备后点击\"刷新端口\"即可恢复。"));
}

void Widget::on_pushButton_4_clicked()
{
    if (ui->textEdit->toPlainText().isEmpty()) {     // 接收区没有内容
        QMessageBox::information(this, QStringLiteral("提示"), QStringLiteral("接收区为空，暂无日志可保存。"));
        return;                                      // 结束
    }

    const QString defaultName = QStringLiteral("串口日志_%1.txt")
                                    .arg(QDateTime::currentDateTime().toString(QStringLiteral("yyyyMMdd_hhmmss"))); // 默认文件名带时间
    const QString path = QFileDialog::getSaveFileName(this, QStringLiteral("保存接收日志"),
                                                      defaultName,
                                                      QStringLiteral("文本文件 (*.txt);;所有文件 (*)")); // 选择保存路径
    if (path.isEmpty())                              // 用户点了取消
        return;                                      // 静默返回（原代码此处会误报错误）

    QFile file(path);                                // 打开目标文件
    if (!file.open(QIODevice::WriteOnly | QIODevice::Text)) { // 只写+文本模式
        QMessageBox::warning(this, QStringLiteral("保存失败"),
                             QStringLiteral("无法写入文件：\n%1\n\n请检查路径权限或换个目录。").arg(file.errorString()));
        return;                                      // 结束
    }

    QTextStream out(&file);                          // 文本流（Qt6 默认 UTF-8 编码）
    out.setGenerateByteOrderMark(true);              // 写入 UTF-8 BOM，Windows 记事本打开中文不乱码
    out << ui->textEdit->toPlainText();              // 一次性写入接收区全部文本
    file.close();                                    // 显式关闭文件，确保落盘（原代码漏了 close）

    QMessageBox::information(this, QStringLiteral("保存成功"),
                             QStringLiteral("日志已保存到：\n%1").arg(path)); // 告知保存位置
}

void Widget::on_clear_input_btn_clicked()
{
    ui->textEdit->clear();                           // 清空接收区
}

void Widget::on_radioButton_clicked()   { m_recvHex = false; } // 接收 ASCII
void Widget::on_radioButton_2_clicked() { m_recvHex = true;  } // 接收 HEX
void Widget::on_radioButton_3_clicked() { m_sendHex = false; } // 发送 ASCII
void Widget::on_radioButton_4_clicked() { m_sendHex = true;  } // 发送 HEX

void Widget::on_checkBox_toggled(bool checked)   { m_stopDisplay = checked; } // 停止显示开关
void Widget::on_checkBox_2_toggled(bool checked) { m_timestamp   = checked; } // 毫秒时间戳开关
void Widget::on_checkBox_3_toggled(bool checked) { m_sendNewLine = checked; } // 发送新行开关

void Widget::on_checkBox_4_toggled(bool checked)
{
    if (checked) {                                   // ---- 勾选：启动循环发送 ----
        bool ok = false;                             // 转换是否成功
        const int ms = ui->lineEdit_2->text().toInt(&ok); // 直接读界面周期（原代码靠 30ms 定时器间接读，存在未初始化风险）
        if (!ok || ms <= 0) {                        // 周期非法
            QMessageBox::warning(this, QStringLiteral("周期无效"),
                                 QStringLiteral("发送周期必须是大于 0 的整数（单位 ms）。"));
            ui->checkBox_4->setChecked(false);       // 回退勾选状态
            return;                                  // 不启动
        }
        m_autoSendTimer->start(ms);                  // 按周期启动定时器，timeout 即发送一次
        ui->lineEdit_2->setEnabled(false);           // 运行中锁定周期输入，防止歧义
    } else {                                         // ---- 取消：停止循环发送 ----
        m_autoSendTimer->stop();                     // 停表
        ui->lineEdit_2->setEnabled(true);            // 解锁周期输入
    }
}