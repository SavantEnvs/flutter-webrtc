// Minimal stand-in for the Flutter Linux embedder header (flutter_linux/flutter_linux.h, part of the
// Flutter engine/GTK, not of this repo). The harnesses never link the GTK embedder glue
// (core_implementations.cc, plugin_registrar.cc); they only need the opaque registrar type that
// linux/flutter/include/flutter/plugin_registrar.h names in its declarations.
#pragma once
typedef struct _FlPluginRegistrar FlPluginRegistrar;
typedef struct { int x; } GObjectClass;
typedef unsigned long GType;
#define G_BEGIN_DECLS
#define G_END_DECLS
