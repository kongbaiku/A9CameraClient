QT       += core gui network multimedia
greaterThan(QT_MAJOR_VERSION, 4): QT += widgets

TARGET = A9CameraClient
TEMPLATE = app

CONFIG += c++14

win32-g++ {
    QMAKE_CXXFLAGS += -finput-charset=UTF-8 -fexec-charset=UTF-8
}
win32-msvc* {
    QMAKE_CXXFLAGS += /utf-8
}

INCLUDEPATH += $$PWD/src

SOURCES += \
    src/main.cpp \
    src/crypto/Aes256Cbc.cpp \
    src/crypto/GzipInflate.cpp \
    src/protocol/PprpcCodec.cpp \
    src/network/A9Discoverer.cpp \
    src/network/A9CameraWorker.cpp \
    src/audio/AudioPlayer.cpp \
    src/recorder/AviMjpegWriter.cpp \
    src/ui/VideoWidget.cpp \
    src/ui/MainWindow.cpp

HEADERS += \
    src/crypto/Aes256Cbc.h \
    src/crypto/GzipInflate.h \
    src/protocol/PprpcCodec.h \
    src/network/A9Discoverer.h \
    src/network/A9CameraWorker.h \
    src/audio/AudioPlayer.h \
    src/recorder/AviMjpegWriter.h \
    src/ui/VideoWidget.h \
    src/ui/MainWindow.h

FORMS += \
    src/ui/MainWindow.ui
