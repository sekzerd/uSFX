# uPack - builds the payload of a uSFX package (encrypted zip or full .exe).
#
# Console application, QtCore only.

TEMPLATE = app
TARGET = uPack
VERSION = 1.1.0.0

QT -= gui
QT += core
CONFIG += c++11 console
CONFIG -= app_bundle

# Console output and diagnostics are UTF-8 (see SetConsoleOutputCP in main.cpp).
msvc: QMAKE_CXXFLAGS += /utf-8

SOURCES += \
    main.cpp

HEADERS += \
    $$PWD/../common/ufsx_common.h

INCLUDEPATH += $$PWD/../common
INCLUDEPATH += $$PWD/../quazip
INCLUDEPATH += $$[QT_INSTALL_HEADERS]/QtZlib
include($$PWD/../quazip/quazip.pri)
DEFINES += QUAZIP_STATIC

CONFIG(debug, release|debug){
    DESTDIR = $$PWD/../debug
    UI_DIR += $$PWD/../debug/upack/ui
    OBJECTS_DIR += $$PWD/../debug/upack/obj
    MOC_DIR += $$PWD/../debug/upack/moc
    RCC_DIR += $$PWD/../debug/upack/rcc

}else{
    DESTDIR = $$PWD/../release
    UI_DIR += $$PWD/../release/upack/ui
    OBJECTS_DIR += $$PWD/../release/upack/obj
    MOC_DIR += $$PWD/../release/upack/moc
    RCC_DIR += $$PWD/../release/upack/rcc

}
