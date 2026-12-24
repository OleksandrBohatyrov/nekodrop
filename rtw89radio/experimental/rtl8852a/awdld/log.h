/* SPDX-License-Identifier: GPL-3.0-or-later */
#pragma once
/* No OWL service logger or external sinks in the client test. */
#define log_error(...) ((void)0)
#define log_warn(...) ((void)0)
