# peartube-ubit-bare

In-process Bare native addon wrapping the embeddable `ubit` Rust/C++20 SDK for PearTube's BareKit worklets (macOS, Android, iOS, and Linux).

- Zero subprocesses and zero WebAssembly/JSPI requirement (works under QuickJS `libqjs`).
- Public-IP SSRF guard and verified `rustls` TLS enforced inside `ubit::Client`.
- Exposes `info(url, opts)` and `download(pageUrl, outDir, opts)` with live progress and cancellation.
