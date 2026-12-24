#ifndef WAVEFORMWIDGET_H                             // 头文件保护宏：防止重复包含
#define WAVEFORMWIDGET_H                             // 定义保护宏

#include <QWidget>                                   // QWidget：所有界面控件的基类
#include <QByteArray>                                // QByteArray：接收到的原始字节缓冲
#include <QList>                                     // QList：批量采样值容器
#include <QtCharts/QChart>                           // QChart：图表本体（管理系列/坐标轴/主题）
#include <QtCharts/QChartView>                       // QChartView：承载 QChart 的显示控件
#include <QtCharts/QLineSeries>                      // QLineSeries：折线数据系列
#include <QtCharts/QValueAxis>                       // QValueAxis：数值型坐标轴

class QCheckBox;                                     // 前置声明：暂停刷新复选框（减少头文件依赖）
class QPushButton;                                   // 前置声明：清空曲线按钮
class QLabel;                                        // 前置声明：提示文字标签

/*
 * WaveformWidget —— 实时波形可视化控件（差异化亮点）
 * 职责：从串口 ASCII 数据流中解析数字（如 STM32 上报的 "25.6\n"），
 *       用 Qt Charts 绘制滚动窗口曲线，用于传感器数据可视化。
 * 设计：固定最大点数 + 滚动窗口，长时间运行内存不膨胀、渲染不卡顿。
 */
class WaveformWidget : public QWidget                // 独立 QWidget，可直接作为 Tab 页嵌入主界面
{
    Q_OBJECT                                         // 启用信号槽机制

public:
    explicit WaveformWidget(QWidget *parent = nullptr); // 构造：搭建图表、坐标轴与工具条

public slots:
    void feedData(const QByteArray &data);           // 槽：喂入串口原始数据，内部完成缓冲/拆包/数字解析
    void clearCurve();                               // 槽：清空曲线与缓冲，采样序号归零

private:
    void appendSamples(const QList<double> &values); // 批量追加点并裁剪超限旧点
    void updateAxes();                               // 按最近可见点刷新 X/Y 轴范围（滚动窗口效果）

    QChart     *m_chart     = nullptr;               // 图表对象（由 QChartView 接管内存）
    QChartView *m_chartView = nullptr;               // 图表显示控件
    QLineSeries *m_series   = nullptr;               // 折线系列（由 QChart 接管内存）
    QValueAxis *m_axisX     = nullptr;               // X 轴：采样点序号
    QValueAxis *m_axisY     = nullptr;               // Y 轴：解析出的数值
    QCheckBox  *m_pauseBox  = nullptr;               // 暂停刷新复选框
    QByteArray  m_buffer;                            // 半包缓冲：存放尚未遇到分隔符的尾部数据
    qint64      m_sampleIndex = 0;                   // 全局采样序号，作为 X 坐标，只增不减

    static constexpr int kMaxPoints     = 1000;      // 曲线最多保留 1000 个点，防止内存无限增长
    static constexpr int kVisiblePoints = 200;       // 视窗固定显示最近 200 个点，形成向左滚动效果
    static constexpr int kMaxBufferSize = 4096;      // 半包缓冲上限：纯数字流无分隔符时的兜底解析阈值
};

#endif // WAVEFORMWIDGET_H                           // 头文件保护宏结束