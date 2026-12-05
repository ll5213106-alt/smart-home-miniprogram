const mqtt = require('../../utils/mqtt.min.js')

// ---------------------------------------------------------------------------
// Editable programme.
//   no   : track number on the board (used in "play:N")
//   dur  : length in seconds, used to end a performance automatically
//   note : short appreciation text shown on the programme card
// ---------------------------------------------------------------------------
var TRACKS = [
  {
    no: 1,
    title: '夜曲 Op.9 No.2',
    composer: '肖邦',
    composerEn: 'Chopin',
    year: 1832,
    dur: 180,
    note: '降E大调夜曲，肖邦二十岁出头时写成。右手旋律如美声歌唱般舒展，装饰音一层层绽开，左手分解和弦轻轻托住夜色。'
  },
  {
    no: 2,
    title: '致爱丽丝',
    composer: '贝多芬',
    composerEn: 'Beethoven',
    year: 1810,
    dur: 180,
    note: 'a小调回旋曲小品，约作于1810年，生前未曾出版，直到1867年才被发现付梓。主题轻柔如低语，中段一度明亮激动，又回到最初的温柔。'
  },
  {
    no: 3,
    title: '爱之梦 第三首',
    composer: '李斯特',
    composerEn: 'Liszt',
    year: 1850,
    dur: 180,
    note: '降A大调，由李斯特同名艺术歌曲改编，诗句劝人「爱吧，趁你还能去爱」。旋律在中音区深情吟唱，两段华彩如叹息般流过。'
  }
]

// MQTT settings
var MQTT_URL = 'wxs://broker.emqx.io:8084/mqtt'  // 可改为自建 broker；真机需配置合法域名
var TOPIC_PREFIX = 'YOUR_TOPIC_PREFIX'  // 与板端 TOPIC_PREFIX 保持一致，勿用默认公共前缀以免冲突
var TOPIC_ONLINE = TOPIC_PREFIX + '/online'
var TOPIC_STATE = TOPIC_PREFIX + '/music/state'
var TOPIC_CMD = TOPIC_PREFIX + '/music/cmd'

// Keyboard strip, 14 keys from E to F: 0 = white key, 1 = black key
// E F F# G G# A A# B C C# D D# E F
var KEY_PATTERN = [0, 0, 1, 0, 1, 0, 1, 0, 0, 1, 0, 1, 0, 0]

// ---------------------------------------------------------------------------
// Helpers
// ---------------------------------------------------------------------------

// Convert a positive integer to a roman numeral (enough for a recital programme)
function toRoman(n) {
  var table = [[50, 'L'], [40, 'XL'], [10, 'X'], [9, 'IX'], [5, 'V'], [4, 'IV'], [1, 'I']]
  var out = ''
  for (var i = 0; i < table.length; i++) {
    while (n >= table[i][0]) {
      out += table[i][1]
      n -= table[i][0]
    }
  }
  return out
}

// Random hex string used for the MQTT client id
function randomHex(len) {
  var s = ''
  while (s.length < len) {
    s += Math.floor(Math.random() * 16).toString(16)
  }
  return s
}

// True for a finite integer number
function isInt(v) {
  return typeof v === 'number' && isFinite(v) && Math.floor(v) === v
}

// "play, stop" -> ['play', 'stop']
function parseCaps(str) {
  var list = []
  var parts = String(str).split(',')
  for (var i = 0; i < parts.length; i++) {
    var c = parts[i].replace(/^\s+|\s+$/g, '').toLowerCase()
    if (c) list.push(c)
  }
  return list
}

// Build the keyboard strip once. Every key gets its own random delay and
// duration, so the CSS animation looks irregular without any JS timers.
function buildKeys() {
  var whiteTotal = 0
  var i
  for (i = 0; i < KEY_PATTERN.length; i++) {
    if (KEY_PATTERN[i] === 0) whiteTotal++
  }

  var keys = []
  var whiteSeen = 0
  for (i = 0; i < KEY_PATTERN.length; i++) {
    var black = KEY_PATTERN[i] === 1
    var delay = (Math.random() * 4).toFixed(2)              // 0 - 4 s
    var duration = (2.4 + Math.random() * 1.8).toFixed(2)   // 2.4 - 4.2 s
    var style = 'animation-delay:' + delay + 's;animation-duration:' + duration + 's;'
    if (black) {
      // A black key sits on the border between two white keys
      style += 'left:' + (whiteSeen / whiteTotal * 100).toFixed(3) + '%;'
    } else {
      whiteSeen++
    }
    keys.push({ id: i, black: black, style: style })
  }
  return keys
}

// Copy TRACKS and add a roman numeral to each item
function buildTracks() {
  var list = []
  for (var i = 0; i < TRACKS.length; i++) {
    var t = TRACKS[i]
    list.push({
      no: t.no,
      roman: toRoman(t.no),
      title: t.title,
      composer: t.composer,
      composerEn: t.composerEn,
      year: t.year,
      dur: t.dur,
      note: t.note
    })
  }
  return list
}

// ---------------------------------------------------------------------------
// Page
// ---------------------------------------------------------------------------
Page({
  data: {
    tracks: [],
    selected: 0,
    cur: {},          // selected track (used by the record and the list)
    card: {},         // track shown on the programme card (changes mid-fade)
    fading: false,

    keys: [],
    performing: false,

    connected: false,
    connText: '未连接',
    boardOnline: false,
    boardText: '演奏台离线',

    caps: [],
    capPause: false,
    capVolUp: false,
    capVolDown: false,

    volBars: [1, 2, 3, 4, 5],
    volLevel: 3
  },

  // Non-render state
  client: null,
  endTimer: null,
  fadeTimer: null,
  rawOnline: false,   // last value of the retained "online" topic
  boardTracks: 0,     // number of tracks reported by the board (info only)

  onLoad: function () {
    var tracks = buildTracks()
    this.setData({
      tracks: tracks,
      selected: 0,
      cur: tracks[0],
      card: tracks[0],
      keys: buildKeys()
    })
    this.connect()
  },

  onUnload: function () {
    this.clearEndTimer()
    if (this.fadeTimer) {
      clearTimeout(this.fadeTimer)
      this.fadeTimer = null
    }
    var client = this.client
    this.client = null
    if (client) client.end(true)
  },

  // ----------------------------- MQTT --------------------------------------

  connect: function () {
    var that = this
    that.setData({ connText: '连接中' })

    var client = mqtt.connect(MQTT_URL, {
      clientId: 'mp_' + randomHex(8),
      keepalive: 30,
      reconnectPeriod: 3000,
      clean: true
    })
    that.client = client

    client.on('connect', function () {
      if (that.client !== client) return
      that.setData({ connected: true, connText: '已连接' })
      that.refreshBoard()
      client.subscribe([TOPIC_ONLINE, TOPIC_STATE], { qos: 0 })
      client.publish(TOPIC_CMD, 'get', { qos: 0, retain: false })
    })

    client.on('reconnect', function () {
      if (that.client !== client) return
      that.setData({ connText: '连接中' })
    })

    client.on('close', function () {
      if (that.client !== client) return
      that.handleLinkDown()
    })

    client.on('offline', function () {
      if (that.client !== client) return
      that.handleLinkDown()
    })

    client.on('error', function (err) {
      if (that.client !== client) return
      console.log('mqtt error', err && err.message)
    })

    client.on('message', function (topic, payload) {
      if (that.client !== client) return
      that.onMqttMessage(topic, payload)
    })
  },

  // Broker link lost: the board counts as offline too
  handleLinkDown: function () {
    this.rawOnline = false
    this.setData({ connected: false, connText: '未连接' })
    this.refreshBoard()
  },

  refreshBoard: function () {
    var on = this.data.connected && this.rawOnline
    this.setData({
      boardOnline: on,
      boardText: on ? '演奏台在线' : '演奏台离线'
    })
  },

  onMqttMessage: function (topic, payload) {
    var text = payload ? payload.toString() : ''

    if (topic === TOPIC_ONLINE) {
      this.rawOnline = text.replace(/\s/g, '') === '1'
      this.refreshBoard()
      return
    }

    if (topic === TOPIC_STATE) {
      this.applyState(text)
    }
  },

  // {"playing":0|1,"track":n,"tracks":n,"caps":"play"}
  applyState: function (text) {
    var state
    try {
      state = JSON.parse(text)
    } catch (e) {
      return
    }
    if (!state || typeof state !== 'object') return

    if (typeof state.caps === 'string') {
      this.setCaps(parseCaps(state.caps))
    }

    if (isInt(state.tracks) && state.tracks >= 0) {
      this.boardTracks = state.tracks
    }

    // Only a board that can change tracks itself (next/prev) really knows
    // which track is playing. A plain trigger board always says 1, so in
    // that case the user's own selection is kept.
    if (isInt(state.track) && (this.hasCap('next') || this.hasCap('prev'))) {
      var idx = this.indexOfTrackNo(state.track)
      if (idx >= 0) this.selectTrack(idx)
    }

    // playing:1 turns the performance on; playing:0 never forces it off,
    // because the page must also work in pure performance mode.
    if (isInt(state.playing) && state.playing === 1 && !this.data.performing) {
      this.beginPerformance(false)
    }
  },

  setCaps: function (caps) {
    this.setData({
      caps: caps,
      capPause: caps.indexOf('pause') !== -1,
      capVolUp: caps.indexOf('vol+') !== -1,
      capVolDown: caps.indexOf('vol-') !== -1
    })
  },

  hasCap: function (name) {
    return this.data.caps.indexOf(name) !== -1
  },

  // Publish a command only when the broker link is up
  sendCmd: function (cmd) {
    if (!this.client || !this.data.connected) return false
    this.client.publish(TOPIC_CMD, cmd, { qos: 0, retain: false })
    return true
  },

  // ----------------------------- Performance -------------------------------

  beginPerformance: function (fromUser) {
    this.setData({ performing: true })
    if (fromUser && this.hasCap('play')) {
      this.sendCmd('play:' + this.data.cur.no)
    }
    this.armEndTimer()
  },

  endPerformance: function (fromUser) {
    this.clearEndTimer()
    this.setData({ performing: false })
    if (fromUser && this.hasCap('stop')) {
      this.sendCmd('stop')
    }
  },

  // One timeout per performance, based on the selected track's duration
  armEndTimer: function () {
    var that = this
    that.clearEndTimer()
    var dur = that.data.cur.dur
    if (!isInt(dur) || dur <= 0) return
    that.endTimer = setTimeout(function () {
      that.endTimer = null
      that.setData({ performing: false })
    }, dur * 1000)
  },

  clearEndTimer: function () {
    if (this.endTimer) {
      clearTimeout(this.endTimer)
      this.endTimer = null
    }
  },

  // ----------------------------- Selection ---------------------------------

  indexOfTrackNo: function (no) {
    var list = this.data.tracks
    for (var i = 0; i < list.length; i++) {
      if (list[i].no === no) return i
    }
    return -1
  },

  selectTrack: function (index) {
    if (index === this.data.selected) return
    var track = this.data.tracks[index]
    if (!track) return
    this.setData({ selected: index, cur: track })
    this.turnPage()
    // A new piece gets a fresh timer if we are performing
    if (this.data.performing) {
      this.armEndTimer()
    } else {
      this.clearEndTimer()
    }
  },

  // 400 ms page turn: fade out 200 ms, swap content, fade in 200 ms
  turnPage: function () {
    var that = this
    if (that.fadeTimer) clearTimeout(that.fadeTimer)
    that.setData({ fading: true })
    that.fadeTimer = setTimeout(function () {
      that.fadeTimer = null
      that.setData({ card: that.data.cur, fading: false })
    }, 200)
  },

  // ----------------------------- Tap handlers ------------------------------

  onSelectTrack: function (e) {
    var index = Number(e.currentTarget.dataset.index)
    if (!isInt(index)) return
    this.selectTrack(index)
  },

  onPrev: function () {
    var n = this.data.tracks.length
    if (!n) return
    this.selectTrack((this.data.selected - 1 + n) % n)
    if (this.hasCap('prev')) this.sendCmd('prev')
  },

  onNext: function () {
    var n = this.data.tracks.length
    if (!n) return
    this.selectTrack((this.data.selected + 1) % n)
    if (this.hasCap('next')) this.sendCmd('next')
  },

  // Always works locally, even with the board offline
  onTogglePlay: function () {
    if (this.data.performing) {
      this.endPerformance(true)
    } else {
      this.beginPerformance(true)
    }
  },

  onPause: function () {
    if (!this.hasCap('pause')) return this.showUnsupported()
    this.sendCmd('pause')
    this.endPerformance(false)
  },

  onVolUp: function () {
    if (!this.hasCap('vol+')) return this.showUnsupported()
    this.sendCmd('vol+')
    this.setData({ volLevel: Math.min(5, this.data.volLevel + 1) })
  },

  onVolDown: function () {
    if (!this.hasCap('vol-')) return this.showUnsupported()
    this.sendCmd('vol-')
    this.setData({ volLevel: Math.max(0, this.data.volLevel - 1) })
  },

  showUnsupported: function () {
    wx.showToast({ title: '当前硬件不支持', icon: 'none' })
  }
})
