#ifndef VIDEOWIDGET_H
#define VIDEOWIDGET_H

#include <QImage>
#include <QString>
#include <QWidget>

class VideoWidget : public QWidget
{
    Q_OBJECT
public:
    // 构造实时视频与历史回放渲染控件
    explicit VideoWidget(QWidget *parent = nullptr);

    // 更新当前显示的视频帧图像并触发重绘
    void setFrame(const QImage &image);

    // 清空当前画面并恢复占位提示文案
    void clearFrame(const QString &placeholder = QString());

    // 更新画面左上角状态 (LIVE / PLAYBACK) 与右上角录制/回放时间叠加信息
    void setOverlayInfo(bool live, bool recording, const QString &recDuration, double fps,
                        bool playback = false, const QString &playbackTimeText = QString());

protected:
    // 重写绘制事件，渲染视频画面与 OSD 状态浮层
    void paintEvent(QPaintEvent *event) override;

private:
    QImage m_image;
    QString m_placeholder;
    bool m_live = false;
    bool m_recording = false;
    QString m_recDuration;
    double m_fps = 0.0;
    bool m_playback = false;
    QString m_playbackTimeText;
};

#endif // VIDEOWIDGET_H
