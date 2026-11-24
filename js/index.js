const binding = require('../binding.js')

async function info (url, { configDir = '', timeoutMs = 45000, controller = null } = {}) {
  if (controller?.aborted) throw new Error('Cancelled')
  const cancel = controller ? binding.createCancel() : null
  const onAbort = cancel ? () => binding.tripCancel(cancel) : null
  if (controller && onAbort) controller.onabort = onAbort
  try {
    const raw = await binding.info(String(url || ''), String(configDir || ''), Number(timeoutMs) || 45000, cancel)
    let parsed
    try {
      parsed = JSON.parse(raw)
    } catch {
      throw new Error('ubit returned no metadata')
    }
    if (parsed?.isDRM) {
      throw Object.assign(new Error('This video is DRM-protected'), { status: 451 })
    }
    return parsed
  } finally {
    if (controller && onAbort && controller.onabort === onAbort) controller.onabort = null
  }
}

async function download (pageUrl, outDir, {
  configDir = '',
  stallTimeout = 30000,
  controller = null,
  onProgress = null,
  audio = false
} = {}) {
  if (controller?.aborted) throw new Error('Cancelled')
  const cancel = controller ? binding.createCancel() : null
  const onAbort = cancel ? () => binding.tripCancel(cancel) : null
  if (controller && onAbort) controller.onabort = onAbort
  try {
    const res = await binding.download(
      String(pageUrl || ''),
      String(outDir || ''),
      String(configDir || ''),
      Number(stallTimeout) || 30000,
      Boolean(audio),
      cancel,
      typeof onProgress === 'function' ? onProgress : null
    )
    return {
      path: res.path,
      size: Number.isSafeInteger(res.size) && res.size >= 0 ? res.size : null
    }
  } finally {
    if (controller && onAbort && controller.onabort === onAbort) controller.onabort = null
  }
}

module.exports = {
  info,
  download,
  binding
}
