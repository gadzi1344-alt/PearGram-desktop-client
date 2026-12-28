# PearGram for Windows

This is a PearGram-branded development build of the OwpenGram Desktop fork of Telegram Desktop. The Windows build targets x64 and the private PearGram backend at 64.188.64.77:2398, DC 2, using its pinned public RSA key. First launch and adding accounts open QR or phone sign-in without the server picker. New installs use the PearGram AppData name. Do not copy tdata from another client or server into this build.

The Android PearGram mark supplies the Windows application icons.

## Test build

The GitHub Actions workflow `PearGram Windows x64 (test build)` prepares the pinned MSVC 14.44 dependencies and produces an unsigned Debug artifact, if successful. It uses the repository's existing test API configuration for the private backend and disables self-updates through build number 0. This is not a production release; real Windows login, runtime dependencies and compatibility need testing. Windows may require developer runtimes for this Debug build.

The original upstream copyright and license notices remain in LICENSE and LEGAL. PearGram's branding and modifications do not change ownership of underlying third-party code. See README.md for upstream provenance and dependency licenses.
