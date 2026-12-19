#pragma once

enum class StartupResult { Ready, Quit, Error };

// Run with the single-instance lock held, before starting networking or worker threads.
StartupResult checkStartupPrerequisites();
