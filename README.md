# Auto-Clamp Dual Flying-Probe PCB Tester

A low-cost flying-probe tester for bare PCBs, based on OpenFPT and built around an ESP32-C6. It has two 5-bar servo arms, two probe-lift servos, an automatic two-jaw board clamp and a laser-cut 3 mm acrylic frame. Test planning is driven by the board's KiCad files.

**Project page with everything in one place:** https://srisanjai01.github.io/Hardware_Hackathon4.0_Automated_PCB_Tester/

**Interactive 3D model:** https://srisanjai01.github.io/Hardware_Hackathon4.0_Automated_PCB_Tester/3D_Model/ (turn it, move the arms, pull the parts apart)

**Live dashboard:** https://srisanjai01.github.io/Hardware_Hackathon4.0_Automated_PCB_Tester/dashboard/ (open in Chrome or Edge; choose **Simulator** to try it without hardware)

**Motion control page:** https://srisanjai01.github.io/Hardware_Hackathon4.0_Automated_PCB_Tester/motion/ (laptop remote control: moves each arm and probe separately, over USB; needs the ESP32-C6 running `pcb_tester` plugged in, and Chrome or Edge on a computer)

**Demo video:** [watch in the browser](https://srisanjai01.github.io/Hardware_Hackathon4.0_Automated_PCB_Tester/Demo_Video/demo_video.mp4) (3 min 36 s)


<table>
  <tr>
    <td align="center" width="50%"><img src="Project_Photos/01_prototype_top_view.jpg" alt="Prototype from above" width="100%"><br><sub>Top view: arm servos, probe-lift servos and the acrylic arms</sub></td>
    <td align="center" width="50%"><img src="Project_Photos/03_prototype_probes_over_board.jpg" alt="Prototype from the front" width="100%"><br><sub>Front view: probe pins over the board, clamp servo below</sub></td>
  </tr>
</table>

## Repository layout

| Folder | Contents |
|---|---|
| [`PCB_Design/`](PCB_Design) | KiCad test boards used as the board under test: 35 × 35 mm with 3 pads, and 40 × 40 mm |
| [`Firmware/`](Firmware) | ESP32-C6 Arduino sketches. [`pcb_tester`](Firmware/pcb_tester) is the one running on the prototype |
| [`CAD_Design/`](CAD_Design) | Laser-cutting layout of the acrylic parts (DXF) |
| [`FirmGen_Deliverables/`](FirmGen_Deliverables) | Exported FirmGen chat, including the prompts and iterations. Download the HTML file and open it in a browser |
| [`Project_Photos/`](Project_Photos) | Prototype and team photos |
| [`Documentation/`](Documentation) | Project documentation (Word and PDF) |
| [`Demo_Video/`](Demo_Video) | Project demo video (MP4) |
| [`3D_Model/`](3D_Model) | Interactive 3D model, made from the team's SOMA CAD model. Open `index.html` in a browser |
| [`motion/`](motion) | Remote control page: each arm and probe separately, the clamp, and a test-point run |
| [`dashboard/`](dashboard) | Web dashboard that reads the KiCad file and plans the tests |

## Status

| Part | State |
|---|---|
| Both arms moving to calculated positions | Working on the prototype |
| Probes up and down | Working on the prototype |
| Clamp closing from both sides, with a stop | Working on the prototype |
| Reading board size, pads and nets from KiCad files | Working in the dashboard |
| Electrical test of a real PCB | Not done yet: probe pins still to be fitted and calibrated. Test results so far are simulated |

## Wiring of the prototype

| ESP32-C6 pin | Connected to |
|---|---|
| GPIO1, GPIO3 | MG995 servos, left arm |
| GPIO0, GPIO2 | MG995 servos, right arm |
| GPIO18, GPIO19 | MG90S servos, probe up/down |
| GPIO20, GPIO21 | Servos, left and right clamp |
| GPIO6, GPIO7 | Probe tips: drive and read (not fitted yet) |

The servos use a separate 5 V supply with its ground joined to the ESP32 ground.

## Dashboard

The dashboard is a plain HTML/JS page in [`dashboard/`](dashboard), with no build step and no external dependencies.

```
python dashboard/serve.py
```

This opens http://127.0.0.1:8080. Use Chrome or Edge, because the USB link uses the Web Serial API, which only runs on `localhost` or https.

### How a test runs

1. **Connect the controller.** Plug the ESP32-C6 in by USB and pick its port. You can also choose **Simulator** to try the full flow without hardware.
2. **Import the PCB.** Drop a `.kicad_pcb` file. As an alternative, drop the Gerber `Edge_Cuts` file together with the IPC-D-356 netlist (KiCad: *File → Fabrication Outputs → IPC-D-356*). The dashboard reads:
   - the board outline, and from it the board size and the diagonal clamp travel check (30–114 mm)
   - every pad with its net and position. `TPx` test points are used when the board has them, otherwise component pads are used.
3. **Test plan.**
   - *Continuity*: pads on the same net, chained nearest-first, expected closed.
   - *Isolation*: each net against its nearest neighbouring net, expected open.
   - Pairs closer than the minimum tip spacing are skipped so the probe holders don't collide.
4. **Start test.**
   1. The clamp closes and the dashboard waits for `clamp_status: firm`.
   2. For each pair, the board coordinates are converted to machine coordinates (the board centre sits on the clamp centre, and y is flipped) and sent as `run_test`.
   3. The firmware solves the IK, lowers the probes, drives probe A and reads probe B on the ADC.
   4. A reading above the threshold (default 1.65 V) counts as connected.
   5. When an expected connection reads open, the dashboard probes pad A against the nearest pads of other nets. If one of them reads connected, the result is a **wrong link** (with the net named), not a broken track.
5. **Live view and report.** The board drawing shows the probes moving, the clamp jaws and each pair coloured by result (closed, open, broken track, short, wrong link, testing now). You can export the results as CSV or JSON.

### Wi-Fi

The **Join Wi-Fi** card sets the board's `WIFI_SSID` and `WIFI_PASS` without editing code:

- **Send to board over USB** stores them in the board's flash. The board joins at once, and again after every restart. This needs `flying_probe` 0.2 or later, or another sketch that uses [`wifi_setup.h`](Firmware/flying_probe/wifi_setup.h).
- **Update an Arduino sketch** replaces the `WIFI_SSID` and `WIFI_PASS` values in a sketch you pick. Upload it afterwards, and don't commit it: the password is in the file as plain text.

Tests still run over USB. Wi-Fi is not used to control the machine yet.

| Message | Use |
|---|---|
| `{"msg_type":"wifi_set","ssid":"…","pass":"…"}` | Save and join |
| `{"msg_type":"wifi_get"}` / `{"msg_type":"wifi_clear"}` | Report / forget |
| `{"msg_type":"wifi_status","state":"off"\|"connecting"\|"connected"\|"failed","ssid":"…","ip":"…","reason":"…"}` | Reply; never includes the password |

### USB protocol (newline-delimited JSON, 115200 baud)

| Direction | Message |
|---|---|
| Host → ESP32 | `{"msg_type":"hello"}` |
| ESP32 → Host | `{"msg_type":"hello","fw":"…","board":"ESP32-C6"}` |
| Host → ESP32 | `{"msg_type":"clamp","action":"close"}` / `"open"` |
| ESP32 → Host | `{"msg_type":"clamp_status","state":"closing"\|"firm"\|"not_firm"\|"opening"\|"open"}` |
| Host → ESP32 | `{"msg_type":"run_test","job_id":101,"test_type":"digital_high_adc_read","arms":[{"arm_id":0,"x":5.1,"y":171.0},{"arm_id":1,"x":-15.5,"y":171.0}],"test_params":{"tx_arm_id":0,"rx_arm_id":1}}` |
| ESP32 → Host | `{"msg_type":"probe_status","job_id":101,"state":"moving"\|"lowered"\|"raised"}` (optional) |
| ESP32 → Host | `{"msg_type":"test_result","job_id":101,"status":"done","result":{"adc_raw":2784,"adc_voltage":2.24}}` |
| Host → ESP32 | `{"msg_type":"stop"}`, which should raise the probes and stop motion |

Lines from the firmware that are not JSON, such as debug prints, are shown in the message log and otherwise ignored.

## Firmware

[`Firmware/pcb_tester`](Firmware/pcb_tester) runs on the prototype. It calculates the servo angles for both arms, refuses positions where the arms could collide, and controls the probes and clamp over USB or Wi-Fi. The Wi-Fi name and password are not in the code; they are sent from the dashboard and kept in the board's flash. The other sketches are the earlier dashboard firmware and servo bench tests.

### `flying_probe`

[`Firmware/flying_probe/flying_probe.ino`](Firmware/flying_probe/flying_probe.ino) is an Arduino sketch. In the Arduino IDE select **ESP32C6 Dev Module**, set **USB CDC On Boot: Enabled**, and install ArduinoJson 7. Only one program can hold the USB port, so close the Serial Monitor before connecting the dashboard.

No servo pin is driven at power-up. `clamp` and `run_test` are refused until the pins, limits and geometry are stored and `calibrated` is set. The ESP32-C6 has 6 LEDC PWM channels, so the two clamp servos use the MCPWM unit.

| Bench message | Use |
|---|---|
| `{"msg_type":"config_get"}` | Show the stored settings |
| `{"msg_type":"config_set","servos":{"lift_a":{"pin":18}}}` | Change only the given settings, and save them |
| `{"msg_type":"servo_move","servo":"lift_a","us":1500,"attach":true}` | Move one servo. The first move jumps at full speed because hobby servos report no position |
| `{"msg_type":"servos_off"}` | Stop driving every servo |
| `{"msg_type":"measure"}` | Read the probes once without moving |

Servo names: `arm_a_l`, `arm_a_r`, `arm_b_l`, `arm_b_r`, `lift_a`, `lift_b`, `clamp_1`, `clamp_2`.

The clamp has no current sensing yet: `firm` means the jaws were driven to their closed position (`"sensed":false`), not that a hold was measured.

### Dashboard files

```
dashboard/
  index.html            page layout
  css/style.css         styling
  js/board.js           KiCad .kicad_pcb, Gerber Edge_Cuts and IPC-D-356 parsers
  js/testplan.js        continuity/isolation pair generation, board → machine coordinates
  js/controller.js      Web Serial link to the ESP32-C6, plus the simulator
  js/view.js            SVG board drawing (pads, pairs, probes, clamp)
  js/wifi.js            Wi-Fi card and Arduino sketch updater
  js/app.js             setup, test run state machine, results, export
  samples/bridge_board.kicad_pcb   52.1 × 30.1 mm demo board with TP1–TP16
  serve.py              local server
```

### Settings

- **Clamp centre X/Y**: where the clamp centres the board, in the arms' coordinate frame. Measure it on the built frame.
- **Closed above (V)**: the ADC threshold. Set it from readings on known-good and deliberately faulty test coupons.
- **Min tip spacing**: pairs whose pads are closer than this are skipped.
