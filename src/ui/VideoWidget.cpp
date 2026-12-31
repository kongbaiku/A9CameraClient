#include "VideoWidget.h"
#include <QFont>
#include <QFontMetrics>
#include <QPainter>
#include <QPaintEvent>

/**
 * @brief 构造视频渲染控件并初始化默认占位文案
 * @param parent 父级窗口控件指针
 * @return 无
 * @note 默认背景为深灰黑色，自适应扩展填充父容器
 */
VideoWidget::VideoWidget(QWidget *parent)
    : QWidget(parent)
    , m_placeholder(QStringLiteral("未连接摄像头\n请先点击「搜索设备」或直接点击「开始直播」"))
{
    setMinimumSize(640, 480);
    setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Expanding);
    setAttribute(Qt::WA_OpaquePaintEvent);
}

/**
 * @brief 设置最新视频帧并请求界面重绘
 * @param image 已解码的视频帧 QImage
 * @return 无
 * @note 需在主 UI 线程调用
 */
void VideoWidget::setFrame(const QImage &image)
{
    m_image = image;
    update();
}

/**
 * @brief 清空视频画面并复位 OSD 叠加状态
 * @param placeholder 断连或空闲状态下的居中提示文本
 * @return 无
 * @note 用于断开摄像头连接时清理残留最后一帧与回放进度文案
 */
void VideoWidget::clearFrame(const QString &placeholder)
{
    m_image = QImage();
    if (!placeholder.isEmpty()) {
        m_placeholder = placeholder;
    }
    m_live = false;
    m_recording = false;
    m_recDuration.clear();
    m_fps = 0.0;
    m_playback = false;
    m_playbackTimeText.clear();
    update();
}

/**
 * @brief 更新 OSD 叠加层显示的连接模式、录制状态、实时帧率及回放播放进度
 * @param live 是否在线
 * @param recording 是否处于本地录制或历史导出状态
 * @param recDuration 右上角红色 REC 徽标文本（如 "00:15" 或 "导出 45%"）
 * @param fps 实时帧率
 * @param playback true 表示当前为 2625 历史回放模式（左上角显示 PLAYBACK），false 显示 LIVE
 * @param playbackTimeText 右上角回放时间进度文本（格式 "HH:MM:SS / HH:MM:SS"）
 * @return 无
 * @note 由主窗口定时器及回放状态切换时调用
 */
void VideoWidget::setOverlayInfo(bool live, bool recording, const QString &recDuration, double fps,
                                 bool playback, const QString &playbackTimeText)
{
    m_live = live;
    m_recording = recording;
    m_recDuration = recDuration;
    m_fps = fps;
    m_playback = playback;
    m_playbackTimeText = playbackTimeText;
    update();
}

/**
 * @brief 绘制视频帧画面及左上角/右上角状态浮层
 * @param event 绘制事件指针（未使用）
 * @return 无
 * @note 使用 SmoothPixmapTransform 保持画面缩放平滑清晰，并根据文本宽度自适应胶囊尺寸
 */
void VideoWidget::paintEvent(QPaintEvent *)
{
    QPainter p(this);
    p.setRenderHint(QPainter::SmoothPixmapTransform, true);
    p.setRenderHint(QPainter::Antialiasing, true);

    p.fillRect(rect(), QColor(18, 20, 24));

    if (!m_image.isNull()) {
        QSize scaled = m_image.size().scaled(size(), Qt::KeepAspectRatio);
        QRect target((width() - scaled.width()) / 2,
                     (height() - scaled.height()) / 2,
                     scaled.width(),
                     scaled.height());
        p.drawImage(target, m_image);

        QFont osdFont = p.font();
        osdFont.setPointSize(10);
        osdFont.setBold(true);
        p.setFont(osdFont);
        const QFontMetrics fm(osdFont);

        // 左上角模式胶囊：直播显示绿色 LIVE，2625 历史回放显示琥珀色 PLAYBACK
        if (m_live) {
            const QString modeTag = m_playback ? QStringLiteral("PLAYBACK") : QStringLiteral("LIVE");
            const QString osd = QStringLiteral("%1  %2x%3  %4 FPS")
                                    .arg(modeTag)
                                    .arg(m_image.width())
                                    .arg(m_image.height())
                                    .arg(m_fps, 0, 'f', 1);
            const int pillW = qMax(220, fm.horizontalAdvance(osd) + 22);
            const QRect pill(14, 14, pillW, 28);
            p.setPen(Qt::NoPen);
            p.setBrush(QColor(0, 0, 0, 155));
            p.drawRoundedRect(pill, 6, 6);
            p.setPen(m_playback ? QColor(255, 196, 64) : QColor(80, 220, 120));
            p.drawText(pill.adjusted(10, 0, -8, 0), Qt::AlignVCenter | Qt::AlignLeft, osd);
        }

        // 右上角胶囊：录制/导出 REC 徽标 + 2625 回放时间进度（同时激活时自动纵向错开不重叠）
        int rightTopY = 14;
        if (m_recording) {
            const QString recText = QStringLiteral("REC ") + m_recDuration;
            const int recW = qMax(154, fm.horizontalAdvance(recText) + 38);
            const QRect recPill(width() - recW - 14, rightTopY, recW, 28);
            p.setPen(Qt::NoPen);
            p.setBrush(QColor(180, 24, 24, 210));
            p.drawRoundedRect(recPill, 6, 6);
            p.setBrush(QColor(255, 255, 255));
            p.drawEllipse(recPill.left() + 10, recPill.top() + 9, 10, 10);
            p.setPen(Qt::white);
            p.drawText(recPill.adjusted(26, 0, -8, 0), Qt::AlignVCenter | Qt::AlignLeft, recText);
            rightTopY += 34;
        }

        if (m_playback && !m_playbackTimeText.isEmpty()) {
            const int pbW = qMax(168, fm.horizontalAdvance(m_playbackTimeText) + 24);
            const QRect pbPill(width() - pbW - 14, rightTopY, pbW, 28);
            p.setPen(Qt::NoPen);
            p.setBrush(QColor(0, 0, 0, 165));
            p.drawRoundedRect(pbPill, 6, 6);
            p.setPen(QColor(255, 214, 102));
            p.drawText(pbPill, Qt::AlignCenter, m_playbackTimeText);
        }
    } else {
        p.setPen(QColor(150, 158, 170));
        QFont f = p.font();
        f.setPointSize(12);
        p.setFont(f);
        p.drawText(rect(), Qt::AlignCenter, m_placeholder);
    }
}
