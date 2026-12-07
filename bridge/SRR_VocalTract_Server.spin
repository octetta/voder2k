{{
==============================================================================
  SRR_VocalTract_Server.spin
  Parallax Propeller P1 SRR VocalTract Synthesizer Server (Spin + PASM)
==============================================================================
  - Cog 0: SRR Wire Framing Engine & VocalTract Frame Dispatcher
  - Cog 1: FullDuplexSerial (PASM UART @ 115,200 baud on P31/P30)
  - Cog 2: VocalTract v1.1 (Chip Gracey's 20 kHz PASM formant synth)
==============================================================================
}}

CON
  _clkmode = xtal1 + pll16x
  _xinfreq = 5_000_000

  ' Pin Configuration
  UART_RX_PIN     = 31
  UART_TX_PIN     = 30
  UART_BAUD       = 115_200
  AUDIO_PIN       = 10                ' VocalTract audio output pin

  ' SRR Protocol Constants
  SRR_MAGIC       = $53525231         ' "SRR1"
  SRR_VERSION     = 1
  SRR_MSG_REQ     = 2
  SRR_MSG_REPLY   = 3
  SRR_MSG_PULSE   = 5

  ' VocalTract Service Definitions
  SVC_VOCALTRACT  = $0051
  OP_VT_GO        = $0001             ' [13B vt_tract, uint16_le time]
  OP_VT_CONFIG    = $0002             ' [uint8 atten (0..7), uint8 pace]
  OP_VT_RESET     = $0004             ' Silence vocal tract
  OP_IDENTIFY     = $0014             ' Returns [backend=2, 1, 1, 0]

  MAX_FRAME_SIZE  = 96

OBJ
  uart : "FullDuplexSerial"
  vt   : "VocalTract"

VAR
  byte  Tract[13]                     ' 13-byte VocalTract parameter block
  byte  RxBuffer[MAX_FRAME_SIZE]
  byte  DecBuffer[MAX_FRAME_SIZE]
  byte  TxBuffer[MAX_FRAME_SIZE]
  byte  TxRaw[MAX_FRAME_SIZE]

PUB Main | rx_len, b
{{ Main entry point: boots UART + VocalTract cog and enters SRR frame loop }}
  uart.start(UART_RX_PIN, UART_TX_PIN, 0, UART_BAUD)
  vt.start(AUDIO_PIN)
  vt.set_attenuation(0)
  vt.set_pace(100)
  bytefill(@Tract, 0, 13)

  rx_len := 0
  repeat
    b := uart.rxcheck
    if b <> -1
      if b == 0
        if rx_len > 0
          ProcessFrame(rx_len)
          rx_len := 0
      else
        if rx_len < (MAX_FRAME_SIZE - 1)
          RxBuffer[rx_len++] := b
        else
          rx_len := 0

PRI ProcessFrame(cobs_len) | dec_len, crc_calc, crc_pkt, msg_type, svc, op, tid_lo, tid_hi, plen, p_payload
  dec_len := DecodeCOBS(@RxBuffer, cobs_len, @DecBuffer)
  if dec_len < 34
    return

  crc_calc := ComputeCRC16(@DecBuffer, dec_len - 2, $FFFF)
  crc_pkt  := DecBuffer[dec_len - 2] | (DecBuffer[dec_len - 1] << 8)
  if crc_calc <> crc_pkt
    return

  if long[@DecBuffer[0]] <> SRR_MAGIC or word[@DecBuffer[4]] <> SRR_VERSION
    return

  msg_type  := word[@DecBuffer[6]]
  svc       := word[@DecBuffer[10]]
  op        := word[@DecBuffer[12]]
  tid_lo    := long[@DecBuffer[20]]
  tid_hi    := long[@DecBuffer[24]]
  plen      := long[@DecBuffer[28]]
  p_payload := @DecBuffer[32]

  if svc == SVC_VOCALTRACT
    if msg_type == SRR_MSG_REQ
      HandleRequest(op, tid_lo, tid_hi, p_payload, plen)
    elseif msg_type == SRR_MSG_PULSE
      HandleOp(op, p_payload, plen)

PRI HandleOp(op, payload, plen) | time_val
  case op
    OP_VT_GO:
      if plen >= 15
        bytemove(@Tract, payload, 13)
        time_val := byte[payload][13] | (byte[payload][14] << 8)
        if time_val < 2
          time_val := 2
        vt.go(@Tract, time_val)

    OP_VT_CONFIG:
      if plen >= 2
        vt.set_attenuation(byte[payload][0] & 7)
        vt.set_pace(byte[payload][1] #> 1)

    OP_VT_RESET:
      bytefill(@Tract, 0, 13)
      vt.go(@Tract, 2)

PRI HandleRequest(op, tid_lo, tid_hi, payload, plen) | resp_byte, ident
  if op == OP_IDENTIFY
    byte[@ident][0] := 2              ' P1_UART
    byte[@ident][1] := 1
    byte[@ident][2] := 1
    byte[@ident][3] := 0
    SendReply(SVC_VOCALTRACT, op, tid_lo, tid_hi, @ident, 4)
  else
    HandleOp(op, payload, plen)
    resp_byte := 0
    SendReply(SVC_VOCALTRACT, op, tid_lo, tid_hi, @resp_byte, 1)

PRI SendReply(svc, op, tid_lo, tid_hi, payload, plen) | raw_len, cobs_len, crc, i
  long[@TxRaw[0]]  := SRR_MAGIC
  word[@TxRaw[4]]  := SRR_VERSION
  word[@TxRaw[6]]  := SRR_MSG_REPLY
  word[@TxRaw[8]]  := 0
  word[@TxRaw[10]] := svc
  word[@TxRaw[12]] := op
  word[@TxRaw[14]] := 0
  long[@TxRaw[16]] := 0
  long[@TxRaw[20]] := tid_lo
  long[@TxRaw[24]] := tid_hi
  long[@TxRaw[28]] := plen

  if plen > 0
    bytemove(@TxRaw[32], payload, plen)

  raw_len := 32 + plen
  crc := ComputeCRC16(@TxRaw, raw_len, $FFFF)
  TxRaw[raw_len++] := crc & $FF
  TxRaw[raw_len++] := (crc >> 8) & $FF

  cobs_len := EncodeCOBS(@TxRaw, raw_len, @TxBuffer)
  TxBuffer[cobs_len++] := 0

  repeat i from 0 to cobs_len - 1
    uart.tx(TxBuffer[i])

PRI DecodeCOBS(src, src_len, dst) : dst_len | src_idx, code, i
  src_idx := 0
  dst_len := 0
  repeat while src_idx < src_len
    code := byte[src][src_idx++]
    if code == 0
      return 0
    repeat i from 1 to code - 1
      if src_idx >= src_len
        return dst_len
      byte[dst][dst_len++] := byte[src][src_idx++]
    if code < $FF and src_idx < src_len
      byte[dst][dst_len++] := 0

PRI EncodeCOBS(src, src_len, dst) : dst_len | code_idx, code, i, b
  code_idx := 0
  dst_len := 1
  code := 1
  repeat i from 0 to src_len - 1
    b := byte[src][i]
    if b == 0
      byte[dst][code_idx] := code
      code_idx := dst_len++
      code := 1
    else
      byte[dst][dst_len++] := b
      code++
      if code == $FF
        byte[dst][code_idx] := code
        code_idx := dst_len++
        code := 1
  byte[dst][code_idx] := code

PRI ComputeCRC16(data_ptr, len, crc) : result | i, b, j
  result := crc
  repeat i from 0 to len - 1
    b := byte[data_ptr][i]
    result ^= (b << 8)
    repeat j from 0 to 7
      if (result & $8000)
        result := ((result << 1) ^ $1021) & $FFFF
      else
        result := (result << 1) & $FFFF
