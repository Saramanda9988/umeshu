import assert from 'node:assert/strict'
import { describe, it } from 'node:test'
import {
  Umeshu,
  UmeshuError,
  UmeshuScalingModeId,
  type UmeshuHostLike,
  type UmeshuSessionEvent,
  encodeGameSettings,
  parseGameFacts,
  parseSessionEvent,
  serializeLaunchRequest,
} from '../index'

const COMPONENT = {
  kind: 'fex-wow64',
  installed: true,
  version: '1.2',
  path: '/runtime/fex',
  detail: null,
}

const FACTS = JSON.stringify({
  arch: 'x86',
  engine: 'kirikiri',
  primary_executable: 'game.exe',
  detected_locale: 'cp932',
  recommended_graphics: 'gdi_dirty_surface',
  schema_version: 1,
})

const SESSION_RESULT = {
  session_id: 's1',
  title: 'Sample',
  exit_code: 0,
  abnormal: false,
  log_dir: null,
  summary: 'Exited normally',
}

class FakeHost implements UmeshuHostLike {
  readonly calls: unknown[][] = []
  error: Error | null = null
  eventCallback?: (eventJson: string) => void
  resolveLaunch?: (value: string) => void

  async isSupported(): Promise<boolean> {
    return true
  }

  async backendInfo(): Promise<string> {
    if (this.error) throw this.error
    return JSON.stringify({
      backend_id: 'umeshu',
      readiness: {
        ready_for_x86: true,
        ready_for_x64: false,
        missing_for_x86: [],
        missing_for_x64: ['fex-arm64ec'],
        components: [COMPONENT],
      },
    })
  }

  async deviceCaps(): Promise<string> {
    return '{"api_level":33}'
  }

  async settingsSchema(): Promise<string> {
    return '{"schema_version":1}'
  }

  async detect(gameDir: string): Promise<string> {
    this.calls.push(['detect', gameDir])
    return FACTS
  }

  async plan(
    factsJson: string,
    settingsJson?: string,
    overridesJson?: string
  ): Promise<string> {
    this.calls.push(['plan', factsJson, settingsJson, overridesJson])
    return '{"prefix_id":"vn"}'
  }

  async validatePlan(planJson: string): Promise<void> {
    this.calls.push(['validate', planJson])
  }

  async installComponentFile(
    kind: string,
    path: string,
    sha256?: string,
    version?: string
  ): Promise<string> {
    this.calls.push(['file', kind, path, sha256, version])
    return JSON.stringify(COMPONENT)
  }

  async installComponentZip(
    kind: string,
    path: string,
    sha256?: string,
    version?: string
  ): Promise<string> {
    this.calls.push(['zip', kind, path, sha256, version])
    return JSON.stringify({ ...COMPONENT, kind })
  }

  async removeComponent(kind: string): Promise<void> {
    this.calls.push(['remove', kind])
  }

  async listPrefixes(): Promise<string> {
    return JSON.stringify([
      {
        prefix_id: 'vn',
        dir: '/prefixes/vn',
        size_bytes: 4294967300,
        last_modified_ms: 1723456789012,
        initialized: true,
        save_dirs: ['/saves'],
      },
    ])
  }

  async deletePrefix(prefixId: string): Promise<void> {
    this.calls.push(['delete', prefixId])
  }

  async resetPrefix(prefixId: string): Promise<void> {
    this.calls.push(['reset', prefixId])
  }

  launch(requestJson: string): Promise<string> {
    this.calls.push(['launch', JSON.parse(requestJson)])
    return new Promise((resolve) => {
      this.resolveLaunch = resolve
    })
  }

  async updateLiveSettings(
    sessionId: string,
    patchJson: string
  ): Promise<void> {
    this.calls.push(['update', sessionId, JSON.parse(patchJson)])
  }

  async stop(sessionId: string): Promise<void> {
    this.calls.push(['stop', sessionId])
  }

  setEventListener(callback?: (eventJson: string) => void): void {
    this.eventCallback = callback
  }
}

describe('Umeshu React Native Nitro binding', () => {
  it('reads nested backend readiness, raw metadata, caps and schema', async () => {
    const host = new FakeHost()
    const api = new Umeshu(host)

    assert.equal(await api.isSupported(), true)
    const info = await api.backendInfo()
    assert.equal(info.readyForX86, true)
    assert.equal(info.readyForX64, false)
    assert.deepEqual(info.missingForX86, [])
    assert.deepEqual(info.missingForX64, ['fex-arm64ec'])
    assert.equal(info.raw.backend_id, 'umeshu')
    assert.equal(info.components[0]?.kind, 'fex-wow64')
    assert.deepEqual(await api.deviceCaps(), { api_level: 33 })
    assert.deepEqual(await api.settingsSchema(), { schema_version: 1 })
  })

  it('detects, passes unmodified facts to planner, and validates plan', async () => {
    const host = new FakeHost()
    const api = new Umeshu(host)

    const game = await api.detect('/games/vn')
    assert.equal(game.arch, 'x86')
    assert.equal(game.engine, 'kirikiri')
    assert.equal(game.primaryExecutable, 'game.exe')
    assert.equal(game.detectedLocale, 'cp932')
    assert.equal(game.recommendedGraphics, 'gdi_dirty_surface')
    assert.equal(game.rawJson, FACTS)
    assert.deepEqual(game.missingRuntimeDlls, [])

    const plan = await api.plan({
      factsJson: game.rawJson,
      settingsJson: '{}',
      overridesJson: '{"scaling":"fit"}',
    })
    assert.equal(plan, '{"prefix_id":"vn"}')
    await api.validatePlan(plan)
    await api.plan({ factsJson: FACTS })

    assert.deepEqual(host.calls, [
      ['detect', '/games/vn'],
      ['plan', FACTS, '{}', '{"scaling":"fit"}'],
      ['validate', plan],
      ['plan', FACTS, undefined, undefined],
    ])
  })

  it('encodes fill and Windows version and preserves missing DLLs', async () => {
    const host = new FakeHost()
    const api = new Umeshu(host)
    const dlls = ['mfc42u.dll', 'mscoree.dll']
    const game = parseGameFacts({ ...JSON.parse(FACTS), missing_runtime_dlls: dlls })
    assert.deepEqual(game.missingRuntimeDlls, dlls)
    assert.deepEqual(JSON.parse(game.rawJson).missing_runtime_dlls, dlls)
    assert.equal(UmeshuScalingModeId.fill, 3)
    assert.equal(encodeGameSettings({}), '{}')
    assert.equal(encodeGameSettings({ windowsVersion: null }), '{}')
    await api.plan({
      factsJson: game.rawJson,
      settingsJson: encodeGameSettings({ windowsVersion: 'win7', scaling: 'fill' }),
    })
    await api.updateLiveSettings('s1', { scaling: 'fill' })
    assert.deepEqual(host.calls, [
      ['plan', game.rawJson, '{"windows_version":"win7","scaling":"fill"}', undefined],
      ['update', 's1', { scaling: 'fill' }],
    ])
  })

  it('installs component file/zip and removes component', async () => {
    const host = new FakeHost()
    const api = new Umeshu(host)

    const status = await api.installComponentFile('fex-wow64', '/fex.dll', {
      sha256: 'hash',
      version: '1.2',
    })
    assert.deepEqual(status, COMPONENT)

    const zip = await api.installComponentZip('dxvk-x64', '/dxvk.zip')
    assert.equal(zip.kind, 'dxvk-x64')
    await api.removeComponent(zip.kind)

    assert.deepEqual(host.calls, [
      ['file', 'fex-wow64', '/fex.dll', 'hash', '1.2'],
      ['zip', 'dxvk-x64', '/dxvk.zip', undefined, undefined],
      ['remove', 'dxvk-x64'],
    ])
  })

  it('lists, resets and deletes prefixes', async () => {
    const host = new FakeHost()
    const api = new Umeshu(host)

    const prefixes = await api.listPrefixes()
    assert.equal(prefixes.length, 1)
    assert.equal(prefixes[0]?.prefixId, 'vn')
    assert.equal(prefixes[0]?.dir, '/prefixes/vn')
    assert.equal(prefixes[0]?.initialized, true)
    assert.equal(prefixes[0]?.sizeBytes, 4294967300)
    assert.equal(prefixes[0]?.lastModified.getTime(), 1723456789012)
    assert.deepEqual(prefixes[0]?.saveDirs, ['/saves'])

    await api.resetPrefix('vn')
    await api.deletePrefix('vn')
    assert.deepEqual(host.calls, [
      ['reset', 'vn'],
      ['delete', 'vn'],
    ])
  })

  it('launches activity, sends live controls while running, and resolves on exit', async () => {
    const host = new FakeHost()
    const api = new Umeshu(host)

    const request = {
      title: 'Sample',
      gameDir: '/games/vn',
      sessionId: 's1',
      planJson: '{}',
      settingsJson: '{"locale":"cp932"}',
      overridesJson: '{"scaling":"integer"}',
      showOverlay: true,
    }
    const pending = api.launch(request)
    await api.updateLiveSettings('s1', { frameRateCap: 30, scaling: 'integer' })
    await api.updateLiveSettings('s1', {
      scaling: 'stretch',
      touchMode: 'trackpad',
      fastForwardMode: 'toggle',
    })
    await api.stop('s1')

    assert.deepEqual(host.calls, [
      [
        'launch',
        {
          title: 'Sample',
          game_dir: '/games/vn',
          session_id: 's1',
          plan_json: '{}',
          settings_json: '{"locale":"cp932"}',
          overrides_json: '{"scaling":"integer"}',
          show_overlay: true,
        },
      ],
      ['update', 's1', { frame_rate_cap: 30, scaling: 'integer' }],
      [
        'update',
        's1',
        {
          scaling: 'stretch',
          touch_mode: 'trackpad',
          fast_forward_mode: 'toggle',
        },
      ],
      ['stop', 's1'],
    ])
    assert.deepEqual(
      serializeLaunchRequest({ title: 'Sample', gameDir: '/games/vn' }),
      { title: 'Sample', game_dir: '/games/vn', show_overlay: false }
    )

    host.resolveLaunch?.(JSON.stringify(SESSION_RESULT))
    const result = await pending
    assert.deepEqual(result, {
      sessionId: 's1',
      title: 'Sample',
      summary: 'Exited normally',
      exitCode: 0,
      abnormal: false,
      logDir: null,
    })
  })

  it('broadcasts session events, skips unknown types, and detaches native listener', () => {
    const host = new FakeHost()
    const api = new Umeshu(host)

    const a: UmeshuSessionEvent[] = []
    const b: UmeshuSessionEvent[] = []
    const unsubA = api.addEventListener((e) => a.push(e))
    const unsubB = api.addEventListener((e) => b.push(e))
    assert.ok(host.eventCallback)

    host.eventCallback?.(JSON.stringify({ type: 'future-event' }))
    host.eventCallback?.(
      JSON.stringify({
        type: 'lifecycle',
        session_id: 's1',
        state: 'running',
        wine_pid: 123,
      })
    )
    host.eventCallback?.(
      JSON.stringify({
        type: 'frame',
        session_id: 's1',
        frame: 4294967301,
        width: 1920,
        height: 1080,
        content_width: 800,
        content_height: 600,
        scaling: 'fit',
      })
    )
    host.eventCallback?.(
      JSON.stringify({
        type: 'exit',
        session_id: 's1',
        result: {
          ...SESSION_RESULT,
          abnormal: true,
          exit_code: null,
          log_dir: '/logs/1',
          summary: 'Stopped',
        },
      })
    )

    assert.deepEqual(a, b)
    assert.equal(a.length, 3)
    assert.deepEqual(a[0], {
      type: 'lifecycle',
      sessionId: 's1',
      state: 'running',
      message: null,
      winePid: 123,
    })
    assert.deepEqual(a[1], {
      type: 'frame',
      sessionId: 's1',
      frame: 4294967301,
      width: 1920,
      height: 1080,
      contentWidth: 800,
      contentHeight: 600,
      scaling: 'fit',
    })
    assert.deepEqual(a[2], {
      type: 'exit',
      sessionId: 's1',
      result: {
        sessionId: 's1',
        title: 'Sample',
        summary: 'Stopped',
        exitCode: null,
        abnormal: true,
        logDir: '/logs/1',
      },
    })

    unsubA()
    assert.ok(host.eventCallback)
    unsubB()
    assert.equal(host.eventCallback, undefined)
    assert.equal(parseSessionEvent({ type: 'unknown' }), null)
  })

  it('maps structured native error codes into UmeshuError', async () => {
    const cases = [
      ['umeshu:unsupported:Umeshu requires Android.', 'unsupported', 'Umeshu requires Android.'],
      ['umeshu:invalid_argument:Bad JSON', 'invalid_argument', 'Bad JSON'],
      ['umeshu:not_found:/missing', 'not_found', '/missing'],
      ['umeshu:session_not_active:Session is not active', 'session_not_active', 'Session is not active'],
      ['umeshu:internal_error:boom', 'internal_error', 'boom'],
      ['unexpected failure', 'internal_error', 'unexpected failure'],
    ] as const

    for (const [nativeMsg, expectedCode, expectedMessage] of cases) {
      const host = new FakeHost()
      host.error = new Error(nativeMsg)
      const api = new Umeshu(host)
      await assert.rejects(
        () => api.backendInfo(),
        (err: unknown) => {
          assert.ok(err instanceof UmeshuError)
          assert.equal(err.code, expectedCode)
          assert.equal(err.message, expectedMessage)
          return true
        }
      )
    }
  })

  it('reports unsupported when Nitro native host is unavailable', async () => {
    const api = new Umeshu()
    assert.equal(await api.isSupported(), false)
    await assert.rejects(
      () => api.backendInfo(),
      (err: unknown) => {
        assert.ok(err instanceof UmeshuError)
        assert.equal(err.code, 'unsupported')
        return true
      }
    )
  })
})

it('preserves diagnostic extensions on exit and lifecycle messages', () => {
  const diagnostics = { primary_id: 7, future: true }
  const result = { ...SESSION_RESULT, diagnostics }
  const exit = parseSessionEvent({ type: 'exit', session_id: 's1', result })
  assert.ok(exit?.type === 'exit')
  assert.deepEqual(exit.result.diagnostics, diagnostics)
  const state = parseSessionEvent({ type: 'lifecycle', session_id: 's1', state: 'failed', diagnostics })
  assert.ok(state?.type === 'lifecycle')
  assert.deepEqual(state.diagnostics, diagnostics)
})
