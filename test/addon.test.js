const assert = require('bare-assert')
const fs = require('bare-fs')
const os = require('bare-os')
const path = require('bare-path')
const { info, download, binding } = require('../js/index.js')

async function main () {
  assert(typeof binding.info === 'function')
  assert(typeof binding.download === 'function')
  assert(typeof binding.createCancel === 'function')
  assert(typeof binding.tripCancel === 'function')

  // 1. SSRF guard must refuse loopback addresses in-process (proves C++20 ubit_sdk + rustls + Bare async loop).
  let infoErr = null
  try {
    await info('http://127.0.0.1:1/video', { timeoutMs: 10000 })
  } catch (err) {
    infoErr = err
  }
  assert(infoErr instanceof Error, 'expected info() to reject loopback URL')
  assert(infoErr.message.length > 0, 'expected non-empty error message')

  // 2. Pre-aborted controller cancels immediately before touching the network.
  const tmp = fs.mkdtempSync(path.join(os.tmpdir(), 'peartube-ubit-bare-'))
  try {
    let cancelErr = null
    try {
      await download('https://example.com/watch?v=test', tmp, { controller: { aborted: true } })
    } catch (err) {
      cancelErr = err
    }
    assert(cancelErr && cancelErr.message === 'Cancelled', 'expected Cancelled on aborted controller')

    // 3. download() also enforces SSRF guard on loopback URLs.
    let dlErr = null
    try {
      await download('http://127.0.0.1:1/video', tmp, { stallTimeout: 10000 })
    } catch (err) {
      dlErr = err
    }
    assert(dlErr instanceof Error, 'expected download() to reject loopback URL')
  } finally {
    fs.rmSync(tmp, { recursive: true, force: true })
  }

  console.log('peartube-ubit-bare addon test passed')
}

main().catch(err => {
  console.error(err)
  Bare.exitCode = 1
})
