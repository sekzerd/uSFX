# uSFX - self-extracting stub.
#
# Links QtCore only: anything from QtGui/QtWidgets would add megabytes to every
# generated installer.  Error reporting goes through the Win32 message box
# (utils.cpp), so the stub keeps working on machines where the payload cannot be
# extracted at all.

TEMPLATE = app
TARGET = uSFX
QT -= gui
QT += core
CONFIG += c++11

SOURCES += \
    main.cpp \
    utils.cpp

HEADERS += \
    utils.h \
    $$PWD/../common/ufsx_common.h

RC_ICONS = icon.ico
VERSION = 1.1.0.0
QMAKE_TARGET_COMPANY = "BeiYingTechnology"
QMAKE_TARGET_DESCRIPTION = "uSFX self-extracting stub"
QMAKE_TARGET_COPYRIGHT = "BeiYingTechnology Copyright(C) 2024"
QMAKE_TARGET_PRODUCT = "uSFX"

INCLUDEPATH += $$PWD/../common
INCLUDEPATH += $$PWD/../quazip
INCLUDEPATH += $$[QT_INSTALL_HEADERS]/QtZlib
include($$PWD/../quazip/quazip.pri)
DEFINES += QUAZIP_STATIC

# Sources and message boxes are UTF-8; without this MSVC reads them as the
# ANSI code page and mangles every non-ASCII literal.
msvc: QMAKE_CXXFLAGS += /utf-8

# MessageBoxW lives in user32; static Qt does not pull it in by itself.
win32: LIBS += -luser32

CONFIG(debug, release|debug){
    DESTDIR = $$PWD/../debug
    UI_DIR += $$PWD/../debug/usfx/ui
    OBJECTS_DIR += $$PWD/../debug/usfx/obj
    MOC_DIR += $$PWD/../debug/usfx/moc
    RCC_DIR += $$PWD/../debug/usfx/rcc
}else{
    DESTDIR = $$PWD/../release
    UI_DIR += $$PWD/../release/usfx/ui
    OBJECTS_DIR += $$PWD/../release/usfx/obj
    MOC_DIR += $$PWD/../release/usfx/moc
    RCC_DIR += $$PWD/../release/usfx/rcc
}
