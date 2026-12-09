import { spawn, type ChildProcessWithoutNullStreams } from 'node:child_process'
import { existsSync } from 'node:fs'
import { dirname, join } from 'node:path'
import { fileURLToPath } from 'node:url'
import type { Context } from '@deepseek-ai/cordis'
import { defineTool } from '@deepseek-ai/dsh-base'

export const name = 'uia-automation'
export const inject = ['tools']

type Deferred = {
  resolve: (value: unknown) => void
  reject: (reason: Error) => void
  timer: ReturnType<typeof setTimeout>
}

type BridgeResponse = { id: number; ok: boolean; result?: unknown; error?: string }

class UiaBridge {
  private process: ChildProcessWithoutNullStreams | undefined
  private buffer = ''
  private sequence = 0
  private readonly pending = new Map<number, Deferred>()

  async call(action: string, parameters: Record<string, unknown> = {}): Promise<unknown> {
    this.ensureStarted()
    const id = ++this.sequence
    return new Promise((resolve, reject) => {
      const timer = setTimeout(() => this.settle(id, new Error(`UIA bridge timed out while running '${action}'.`)), 30_000)
      this.pending.set(id, { resolve, reject, timer })
      this.process!.stdin.write(`${JSON.stringify({ id, action, parameters })}\n`, error => {
        if (error) this.settle(id, error)
      })
    })
  }

  stop(): void {
    this.rejectAll(new Error('UIA bridge stopped.'))
    this.process?.kill()
    this.process = undefined
    this.buffer = ''
  }

  private ensureStarted(): void {
    if (this.process?.exitCode === null) return
    const executable = process.env.UIA_BRIDGE_PATH ?? join(dirname(fileURLToPath(import.meta.url)), '../bin/UiaBridge.exe')
    if (!existsSync(executable)) throw new Error(`UIA bridge was not found at '${executable}'. Set UIA_BRIDGE_PATH or copy UiaBridge.exe into the plugin bin directory.`)

    const child = spawn(executable, [], { stdio: ['pipe', 'pipe', 'pipe'], windowsHide: true })
    this.process = child
    child.stdout.on('data', chunk => this.read(chunk.toString()))
    child.stderr.on('data', chunk => console.warn(`[uia-automation] bridge: ${chunk.toString().trim()}`))
    child.on('error', error => this.rejectAll(error))
    child.on('exit', (code, signal) => {
      this.process = undefined
      this.rejectAll(new Error(`UIA bridge exited (${signal ?? code ?? 'unknown'}).`))
    })
  }

  private read(chunk: string): void {
    this.buffer += chunk
    let newline: number
    while ((newline = this.buffer.indexOf('\n')) >= 0) {
      const line = this.buffer.slice(0, newline).trim()
      this.buffer = this.buffer.slice(newline + 1)
      if (!line) continue
      try {
        const response = JSON.parse(line) as BridgeResponse
        this.settle(response.id, response.ok ? undefined : new Error(response.error ?? 'UIA bridge failed.'), response.result)
      } catch (error) {
        console.warn('[uia-automation] ignored malformed bridge response', error)
      }
    }
  }

  private settle(id: number, error?: Error, result?: unknown): void {
    const deferred = this.pending.get(id)
    if (!deferred) return
    this.pending.delete(id)
    clearTimeout(deferred.timer)
    error ? deferred.reject(error) : deferred.resolve(result)
  }

  private rejectAll(error: Error): void {
    for (const [id] of this.pending) this.settle(id, error)
  }
}

type CdpTarget = { id: string; type: string; title: string; url: string; webSocketDebuggerUrl?: string }

class CdpClient {
  private readonly pending = new Map<number, { resolve: (value: any) => void; reject: (reason: Error) => void; timer: ReturnType<typeof setTimeout> }>()
  private sequence = 0
  private socket: WebSocket | undefined

  static async listTargets(port: number): Promise<CdpTarget[]> {
    const response = await fetch(`http://127.0.0.1:${port}/json/list`)
    if (!response.ok) throw new Error(`CDP discovery failed (${response.status}). Start the target with --remote-debugging-port=${port}.`)
    return (await response.json() as CdpTarget[]).filter(target => target.type === 'page')
  }

  static async withPage<T>(parameters: Record<string, unknown>, callback: (client: CdpClient) => Promise<T>): Promise<T> {
    const port = CdpClient.port(parameters)
    const targets = await CdpClient.listTargets(port)
    const targetId = stringValue(parameters, 'targetId')
    const urlContains = stringValue(parameters, 'urlContains')
    const target = targetId ? targets.find(item => item.id === targetId) : targets.find(item => urlContains ? item.url.includes(urlContains) : true)
    if (!target?.webSocketDebuggerUrl) throw new Error('No matching debuggable page was found. Use cdp_list_targets to choose targetId.')
    const client = new CdpClient()
    await client.connect(target.webSocketDebuggerUrl)
    try { return await callback(client) } finally { client.close() }
  }

  async evaluate<T>(expression: string): Promise<T> {
    const response = await this.call('Runtime.evaluate', { expression, awaitPromise: true, returnByValue: true })
    if (response.exceptionDetails) throw new Error(response.exceptionDetails.text ?? 'The page rejected the CDP expression.')
    return response.result?.value as T
  }

  private static port(parameters: Record<string, unknown>): number {
    const supplied = parameters.port
    const port = typeof supplied === 'number' ? supplied : Number(process.env.CHROME_DEBUG_PORT ?? 9222)
    if (!Number.isInteger(port) || port < 1 || port > 65535) throw new Error('CDP port must be an integer from 1 to 65535.')
    return port
  }

  private async connect(url: string): Promise<void> {
    const socket = new WebSocket(url)
    this.socket = socket
    await new Promise<void>((resolve, reject) => {
      socket.addEventListener('open', () => resolve(), { once: true })
      socket.addEventListener('error', () => reject(new Error('Unable to connect to the CDP WebSocket.')), { once: true })
    })
    socket.addEventListener('message', event => {
      const message = JSON.parse(String(event.data)) as { id?: number; result?: any; error?: { message?: string } }
      if (message.id === undefined) return
      const pending = this.pending.get(message.id)
      if (!pending) return
      this.pending.delete(message.id)
      clearTimeout(pending.timer)
      message.error ? pending.reject(new Error(message.error.message ?? 'CDP request failed.')) : pending.resolve(message.result)
    })
    socket.addEventListener('close', () => this.rejectAll(new Error('CDP WebSocket closed.')))
  }

  private call(method: string, params: Record<string, unknown>): Promise<any> {
    if (!this.socket || this.socket.readyState !== WebSocket.OPEN) return Promise.reject(new Error('CDP is not connected.'))
    const id = ++this.sequence
    return new Promise((resolve, reject) => {
      const timer = setTimeout(() => {
        if (!this.pending.delete(id)) return
        reject(new Error(`CDP timed out while running '${method}'.`))
      }, 30_000)
      this.pending.set(id, { resolve, reject, timer })
      this.socket!.send(JSON.stringify({ id, method, params }))
    })
  }

  private close(): void { this.socket?.close(); this.socket = undefined }
  private rejectAll(error: Error): void { for (const [id, pending] of this.pending) { this.pending.delete(id); clearTimeout(pending.timer); pending.reject(error) } }
}

function stringValue(parameters: Record<string, unknown>, name: string): string | undefined { return typeof parameters[name] === 'string' ? parameters[name] as string : undefined }
function requiredString(parameters: Record<string, unknown>, name: string): string { return stringValue(parameters, name) ?? (() => { throw new Error(`'${name}' is required.`) })() }
function selectorScript(selector: string, body: string): string { return `(() => { const selector = ${JSON.stringify(selector)}; const element = document.querySelector(selector); if (!element) throw new Error('No element matches: ' + selector); ${body} })()` }

export function apply(ctx: Context) {
  const bridge = new UiaBridge()
  ctx.effect(() => () => bridge.stop())

  ctx.tools.register(defineTool({ name: 'uia_get_desktop', description: '获取 Windows 桌面根元素，作为 UI 自动化检索的起点。', parameters: {}, execute: () => bridge.call('getDesktop') }))
  ctx.tools.register(defineTool({ name: 'uia_find_element', description: '在桌面或指定父元素下查找第一个满足条件的 UI 元素。至少提供一个定位条件。', parameters: { name: { type: 'string', description: '元素名称' }, automationId: { type: 'string', description: '自动化 ID' }, className: { type: 'string', description: '窗口类名' }, controlType: { type: 'string', description: '控件类型，例如 Button 或 Edit' }, parentElementId: { type: 'string', description: '可选的父元素句柄' } }, execute: (parameters: Record<string, unknown>) => bridge.call('findElement', parameters) }))
  ctx.tools.register(defineTool({ name: 'uia_get_children', description: '列出指定 UI 元素的直接子控件。', parameters: { elementId: { type: 'string', description: '元素句柄', required: true }, limit: { type: 'number', description: '最大返回数量，默认 100' } }, execute: (parameters: Record<string, unknown>) => bridge.call('getChildren', parameters) }))
  ctx.tools.register(defineTool({ name: 'uia_click', description: '调用元素的 Invoke、SelectionItem 或 Toggle 模式。', parameters: { elementId: { type: 'string', description: '元素句柄', required: true } }, execute: (parameters: Record<string, unknown>) => bridge.call('click', parameters) }))
  ctx.tools.register(defineTool({ name: 'uia_set_text', description: '通过 ValuePattern 设置输入控件文本。', parameters: { elementId: { type: 'string', description: '元素句柄', required: true }, text: { type: 'string', description: '要写入的文本', required: true } }, execute: (parameters: Record<string, unknown>) => bridge.call('setText', parameters) }))
  ctx.tools.register(defineTool({ name: 'uia_release_element', description: '释放无需再使用的元素句柄。', parameters: { elementId: { type: 'string', description: '元素句柄', required: true } }, execute: (parameters: Record<string, unknown>) => bridge.call('releaseElement', parameters) }))

  ctx.tools.register(defineTool({ name: 'cdp_list_targets', description: '列出 Chromium/Electron 的可调试页面。目标程序必须以 --remote-debugging-port 启动；默认端口为 9222 或 CHROME_DEBUG_PORT。', parameters: { port: { type: 'number', description: '可选的远程调试端口' } }, execute: (parameters: Record<string, unknown>) => CdpClient.listTargets(typeof parameters.port === 'number' ? parameters.port : Number(process.env.CHROME_DEBUG_PORT ?? 9222)) }))
  ctx.tools.register(defineTool({ name: 'cdp_query', description: '使用 CSS 选择器读取 Chromium/Electron 页面元素。用 targetId 或 urlContains 指定页面。', parameters: { selector: { type: 'string', description: 'CSS 选择器', required: true }, targetId: { type: 'string', description: 'cdp_list_targets 返回的页面 ID' }, urlContains: { type: 'string', description: '按 URL 片段选择页面' }, port: { type: 'number', description: '远程调试端口' }, limit: { type: 'number', description: '最多返回的元素数量，默认 20' } }, execute: async (parameters: Record<string, unknown>) => {
    const selector = requiredString(parameters, 'selector')
    const limit = Math.max(1, Math.min(100, typeof parameters.limit === 'number' ? parameters.limit : 20))
    return CdpClient.withPage(parameters, client => client.evaluate(`(() => { const selector = ${JSON.stringify(selector)}, limit = ${limit}; return Array.from(document.querySelectorAll(selector)).slice(0, limit).map((element, index) => ({ index, tagName: element.tagName, id: element.id, className: element.className, role: element.getAttribute('role'), ariaLabel: element.getAttribute('aria-label'), text: (element.innerText || element.textContent || '').trim().slice(0, 500), value: 'value' in element ? element.value : undefined })); })()`))
  } }))
  ctx.tools.register(defineTool({ name: 'cdp_click', description: '通过 CSS 选择器点击 Chromium/Electron 页面元素。', parameters: { selector: { type: 'string', description: 'CSS 选择器', required: true }, targetId: { type: 'string', description: '页面 ID' }, urlContains: { type: 'string', description: 'URL 片段' }, port: { type: 'number', description: '远程调试端口' } }, execute: async (parameters: Record<string, unknown>) => CdpClient.withPage(parameters, client => client.evaluate(selectorScript(requiredString(parameters, 'selector'), "element.scrollIntoView({ block: 'center', inline: 'center' }); element.click(); return { clicked: true, tagName: element.tagName };"))) }))
  ctx.tools.register(defineTool({ name: 'cdp_set_text', description: '通过 CSS 选择器设置 input、textarea 或 contenteditable 元素的文本，并派发 input/change 事件。', parameters: { selector: { type: 'string', description: 'CSS 选择器', required: true }, text: { type: 'string', description: '要写入的文本', required: true }, targetId: { type: 'string', description: '页面 ID' }, urlContains: { type: 'string', description: 'URL 片段' }, port: { type: 'number', description: '远程调试端口' } }, execute: async (parameters: Record<string, unknown>) => {
    const text = requiredString(parameters, 'text')
    return CdpClient.withPage(parameters, client => client.evaluate(selectorScript(requiredString(parameters, 'selector'), `const text = ${JSON.stringify(text)}; const proto = element instanceof HTMLTextAreaElement ? HTMLTextAreaElement.prototype : element instanceof HTMLInputElement ? HTMLInputElement.prototype : null; const setter = proto && Object.getOwnPropertyDescriptor(proto, 'value')?.set; if (setter) setter.call(element, text); else if (element.isContentEditable) element.textContent = text; else throw new Error('Element is not editable.'); element.dispatchEvent(new InputEvent('input', { bubbles: true, inputType: 'insertText', data: text })); element.dispatchEvent(new Event('change', { bubbles: true })); return { set: true };`)))
  } }))
}
