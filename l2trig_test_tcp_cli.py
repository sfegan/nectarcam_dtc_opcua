"""
l2trig_test_tcp_cli.py

Comprehensive Test CLI for the TCP-based L2Trigger API.
Provides access to all protocol commands and detailed status info.

Copyright 2026, Stephen Fegan <sfegan@llr.in2p3.fr>
"""

import asyncio
import sys
import argparse
import re
from l2trig_api import L2TriggerSystem, VALID_SLOTS

def parse_slots(args):
    if not args:
        return []
    
    first_arg = args[0].lower()
    if first_arg == "all" or first_arg == "default":
        return VALID_SLOTS
    
    slot_str = " ".join(args).replace(',', ' ')
    slots = set()
    for part in slot_str.split():
        if '-' in part:
            try:
                start_str, end_str = part.split('-', 1)
                start = int(start_str)
                end = int(end_str)
                for s in range(start, end + 1):
                    if s in VALID_SLOTS:
                        slots.add(s)
            except ValueError:
                print(f"Warning: Invalid range format: {part}")
        else:
            try:
                s = int(part)
                if s in VALID_SLOTS:
                    slots.add(s)
                else:
                    print(f"Warning: Slot {s} is not valid. Valid slots are: {VALID_SLOTS}")
            except ValueError:
                print(f"Warning: Invalid slot format: {part}")
    
    return sorted(list(slots))

def parse_immutable(args):
    if not args:
        return None
    
    cmd_lower = args[0].lower()
    if cmd_lower == "default":
        return {21: 0xF800}
    if cmd_lower == "none":
        return {}
    
    imm = {}
    arg_str = " ".join(args).replace(',', ' ')
    for part in arg_str.split():
        match = re.match(r"S(\d+)C(\d+)", part, re.IGNORECASE)
        if match:
            s = int(match.group(1))
            c = int(match.group(2))
            if s in VALID_SLOTS and 1 <= c <= 15:
                imm[s] = imm.get(s, 0) | (1 << c)
            else:
                print(f"Warning: Slot {s} or Channel {c} is not valid.")
        else:
            print(f"Warning: Invalid format for immutable: {part}. Use 'S<slot>C<ch>'.")
    
    return imm

def print_help():
    print("\nSystem Commands:")
    print("  set_active_slots <all|slots> - Set active slots (e.g. 'all', '1-9,13-21')")
    print("  set_immutable <default|none|list> - Set immutable channels (e.g. 'default', 'none', 'S1C1 S21C15')")
    print("  ramp <0|1>               - Trigger global power ramp")
    print("  emergency                - Trigger emergency shutdown")
    print("  ping                     - Send immediate keepalive/ping")
    print("  all_trig <0|1>           - Set all trigger contributions")
    print("  all_delay <val>          - Set all trigger delays (0-255)")
    print("  keepalive <0|1>          - Toggle keepalive on/off (1=on, 0=off)")
    
    print("\nL2CB (Global) Commands:")
    print("  l2cb                     - Get L2CB status (Firmware, Uptime, Control bits, Params)")
    print("  mcf <0|1>                - Set MCF enable")
    print("  glitch <0|1>             - Set Busy Glitch Filter enable")
    print("  tib <0|1>                - Set TIB Trigger Busy Block enable")
    print("  thresh <val>             - Set MCF threshold (0-511)")
    print("  mcf_delay <val>          - Set MCF delay (0-15, in 5ns steps)")
    print("  deadtime <val>          - Set L1 deadtime (0-255, in 5ns steps)")
    print("  busy_mask <val>         - Set unified 32-bit busy mask")
    print("  busy_slot <slot> <0|1>  - Set busy enable for a specific slot")
    print("  tib_reset               - Reset TIB event counter")
    print("  l1scalers_en <0|1>      - Disable or enable L1 counters on all slots")
    print("  clock_local <0|1>       - Clock/PPS from local oscillator (1, test mode) or TIB (0)")
    print("  backloop <0|1>          - L1A back-loop from trigger-up (test mode)")
    print("  busy_seq <0|1>          - L1A / FEB-BUSY sequence")
    print("  busy_timeout <us>       - Set BUSY timeout (0-255 us)")
    print("  busy_timeout_clear      - Clear the sticky BUSY timeout flag")

    print("\nCTDB (Per-Slot/Channel) Commands:")

    print("  mon <slot>               - Get monitoring for a slot (currents, errors, pwr mask)")
    print("  mon_all                  - Get monitoring for all active slots")
    print("  cfg <slot>               - Get configuration for a slot (fw, limits, trig mask/delays)")
    print("  fast_poll                - Get fast poll (L2CB + All Monitoring)")
    print("  slow_poll                - Get slow poll (All Configuration)")
    print("  l1scalers                - Get L1 scalers for all active slots")
    print("  pwr <slot> <ch> <0|1>    - Set channel power")
    print("  trig <slot> <ch> <0|1>   - Set channel trigger contribution")
    print("  trig_delay <slot> <ch> <v>- Set channel trigger delay (0-255, 37ps steps)")
    print("  limits <slot> <min> <max>- Set slot current limits (hex counts)")
    
    print("\nArtifact & Firmware Commands:")
    print("  artifact_status <id>               - Get status of artifact (0/ctdb, 1/l2cb)")
    print("  artifact_clear <id>                - Clear artifact on server (0/ctdb, 1/l2cb)")
    print("  artifact_upload_raw_bytes <id> <file> [addr] - Upload raw binary file (0/ctdb, 1/l2cb)")
    print("  artifact_upload_mcs <id> <file>    - Parse and upload Intel MCS file (0/ctdb, 1/l2cb)")
    print("  flash_ctdb <slot>                  - Trigger CTDB firmware flash for slot")
    print("  flash_l2cb                         - Trigger L2CB firmware flash")

    print("\nOther:")
    print("  help                     - Show this help")
    print("  quit                     - Exit")

async def run_cli(host, port, keepalive_enabled):
    system = L2TriggerSystem(host, port)
    try:
        await system.connect()
        print(f"Connected to {host}:{port}")
    except Exception as e:
        print(f"Failed to connect: {e}")
        return

    # Keepalive state and task
    keepalive_state = {"enabled": keepalive_enabled, "task": None}
    
    async def keepalive_loop():
        """Background task to send keepalive messages every second"""
        while keepalive_state["enabled"]:
            try:
                await asyncio.sleep(1.0)
                if keepalive_state["enabled"]:
                    await system.keepalive()
            except Exception as e:
                print(f"Keepalive error: {e}")
                # Don't break the loop, just continue
    
    # Start keepalive task if enabled
    if keepalive_enabled:
        keepalive_state["task"] = asyncio.create_task(keepalive_loop())
        print("Keepalive enabled (1s interval)")
    else:
        print("Keepalive disabled")

    print_help()
    
    # Set default configuration on startup
    print() # Add blank line for readability
    current_active = VALID_SLOTS
    current_imm = {21: 0xF800}
    try:
        await system.set_config(current_active, current_imm)
        print(f"Default configuration applied: {len(current_active)} slots active, S21C11-15 immutable.")
    except Exception as e:
        print(f"Warning: Failed to apply default configuration: {e}")

    while True:
        try:
            line = await asyncio.get_event_loop().run_in_executor(None, input, "> ")
            parts = line.split()
            if not parts:
                continue
            
            cmd = parts[0].lower()
            
            if cmd == "quit":
                break
            elif cmd == "help":
                print_help()
            
            elif cmd == "set_active_slots":
                active = parse_slots(parts[1:])
                if not active:
                    print("Error: No valid slots specified. Use 'set_active_slots all' or a list of slots.")
                    continue
                current_active = active
                current_imm = {} # Clear immutable by default as requested
                await system.set_config(current_active, current_imm)
                print(f"Active slots set: {current_active}. Immutable channels cleared.")

            elif cmd == "set_immutable":
                imm = parse_immutable(parts[1:])
                if imm is None:
                    print("Error: No immutable channels specified. Use 'default', 'none', or a list like 'S1C1,S1C2'.")
                    continue
                current_imm = imm
                await system.set_config(current_active, current_imm)
                print(f"Immutable channels set. Slots with immutable channels: {list(current_imm.keys())}")

            elif cmd == "ramp":
                val = int(parts[1])
                await system.ramp_power(val == 1)
                print(f"Ramp {'enabled' if val == 1 else 'disabled'} started.")

            elif cmd == "emergency":
                await system.emergency_shutdown()
                print("Emergency shutdown sent.")

            elif cmd == "ping":
                await system.keepalive()
                print("Keepalive (ping) sent.")

            elif cmd == "all_trig":
                val = int(parts[1])
                await system.set_all_trigger_enabled(val == 1)
                print(f"All trigger contributions {'enabled' if val == 1 else 'disabled'}.")

            elif cmd == "all_delay":
                val = int(parts[1])
                await system.set_all_trigger_delay(val)
                print(f"All trigger delays set to {val}.")
            
            elif cmd == "keepalive":
                val = int(parts[1])
                was_enabled = keepalive_state["enabled"]
                keepalive_state["enabled"] = (val == 1)
                
                if not was_enabled and keepalive_state["enabled"]:
                    # Starting keepalive
                    keepalive_state["task"] = asyncio.create_task(keepalive_loop())
                    print("Keepalive enabled (1s interval)")
                elif was_enabled and not keepalive_state["enabled"]:
                    # Stopping keepalive
                    if keepalive_state["task"]:
                        keepalive_state["task"].cancel()
                        try:
                            await keepalive_state["task"]
                        except asyncio.CancelledError:
                            pass
                    print("Keepalive disabled")
                else:
                    print(f"Keepalive already {'enabled' if keepalive_state['enabled'] else 'disabled'}")

            elif cmd == "l2cb":
                s = await system.get_l2cb_status()
                print(f"L2CB Status:")
                print(f"  Firmware:  0x{s.firmware_version:04x}")
                print(f"  Uptime:    {s.uptime} ns")
                print(f"  Control:   MCF={s.mcf_enabled}, Glitch={s.busy_glitch_filter_enabled}, TIB_Block={s.tib_trigger_busy_block_enabled}")
                print(f"  MCF Thr:   {s.mcf_threshold}")
                print(f"  MCF Delay: {s.mcf_delay_ns} ns")
                print(f"  L1 Dead:   {s.l1_deadtime_ns} ns")
                print(f"  TIB Input Count:  {s.tib_input_count}")
                print(f"  TIB Output Count: {s.tib_output_count}")
                print(f"  Busy Mask: 0x{s.busy_mask:08x}")
                print(f"  Busy Stuck: 0x{s.busy_stuck:08x}")
                print(f"  Test Modes: ClockLocal={s.clock_source_local}, L1ABackloop={s.l1a_backloop_enabled}, L1ABusySeq={s.l1a_busy_sequence_enabled}")
                print(f"  BUSY Timeout: {s.busy_timeout_us} us (error flag: {s.busy_timeout_error})")
                print(f"  Status:    0x{s.status_raw:04x} TIBBusyStuck={s.tib_busy_stuck}, PLLLocked={s.tib_clock_locked}, "
                      f"OutputsRunning={s.clock_outputs_running}, PPSAligned={s.clock_pps_aligned}, PPSPhaseError={s.pps_phase_error}, "
                      f"LockLost={s.clock_lock_lost}, ActiveSource={'LOCAL' if s.active_clock_source_local else 'TIB'}")

            elif cmd == "mcf":
                await system.set_mcf_enabled(int(parts[1]) == 1)
                print("MCF set.")
            elif cmd == "glitch":
                await system.set_glitch_filter_enabled(int(parts[1]) == 1)
                print("Glitch filter set.")
            elif cmd == "tib":
                await system.set_tib_block_enabled(int(parts[1]) == 1)
                print("TIB block set.")
            elif cmd == "thresh":
                await system.set_mcf_threshold(int(parts[1]))
                print("MCF threshold set.")
            elif cmd == "mcf_delay":
                await system.set_mcf_delay(int(parts[1]))
                print("MCF delay set.")
            elif cmd == "deadtime":
                await system.set_l1_deadtime(int(parts[1]))
                print("L1 deadtime set.")
            elif cmd == "busy_mask":
                val = int(parts[1], 0) # Allow hex input
                await system.set_busy_enable_mask(val)
                print(f"Busy mask set to 0x{val:08x}.")
            elif cmd == "busy_slot":
                slot = int(parts[1])
                on = int(parts[2]) == 1
                await system.set_busy_enable_slot(slot, on)
                print(f"Busy for slot {slot} {'enabled' if on else 'disabled'}.")
            elif cmd == "tib_reset":
                await system.reset_tib_event_count()
                print("TIB event counter reset.")
            elif cmd == "l1scalers_en":
                enabled = int(parts[1]) == 1
                await system.set_l1_scalers_enabled(enabled)
                print(f"L1 counters {'started' if enabled else 'stopped'}.")
            elif cmd == "clock_local":
                await system.set_clock_source_local(int(parts[1]) == 1)
                print("Clock source set.")
            elif cmd == "backloop":
                await system.set_l1a_backloop_enabled(int(parts[1]) == 1)
                print("L1A back-loop set.")
            elif cmd == "busy_seq":
                await system.set_l1a_busy_sequence_enabled(int(parts[1]) == 1)
                print("L1A busy sequence set.")
            elif cmd == "busy_timeout":
                await system.set_busy_timeout(int(parts[1]))
                print("BUSY timeout set.")
            elif cmd == "busy_timeout_clear":
                await system.clear_busy_timeout_error()
                print("BUSY timeout flag cleared.")

            elif cmd == "mon":
                slot = int(parts[1])
                m = await system.get_ctdb_monitoring(slot)
                print(f"Slot {m.slot} Monitoring:")
                print(f"  CTDB Current: {m.ctdb_current_ma:.2f} mA")
                print(f"  Power Mask:   0x{m.power_enabled_mask:04x}")
                print(f"  Errors:       Over=0x{m.over_current_errors:04x}, Under=0x{m.under_current_errors:04x}")
                print(f"  L1 Scaler:    {'Active' if m.l1scaler_active else 'Inactive'}")
                print(f"  Ch Currents:  " + ", ".join([f"{c:.1f}" for c in m.channel_currents_ma]))

            elif cmd == "mon_all":
                data = await system.get_all_monitoring()
                if not data:
                    print("No active slots monitored.")
                for slot in sorted(data.keys()):
                    m = data[slot]
                    err = m.over_current_errors | m.under_current_errors
                    print(f"Slot {slot:2d}: CTDB={m.ctdb_current_ma:6.1f} mA, Pwr=0x{m.power_enabled_mask:04x}, Err=0x{err:04x}{', L1 Active' if m.l1scaler_active else ''}")

            elif cmd == "fast_poll":
                s, data = await system.get_fast_poll()
                print(f"L2CB Status:")
                print(f"  Firmware:  0x{s.firmware_version:04x}")
                print(f"  Uptime:    {s.uptime} ns")
                print(f"  Control:   MCF={s.mcf_enabled}, Glitch={s.busy_glitch_filter_enabled}, TIB_Block={s.tib_trigger_busy_block_enabled}")
                print(f"  MCF Thr:   {s.mcf_threshold}")
                print(f"  MCF Delay: {s.mcf_delay_ns} ns")
                print(f"  L1 Dead:   {s.l1_deadtime_ns} ns")
                print(f"  TIB Input Count:  {s.tib_input_count}")
                print(f"  TIB Output Count: {s.tib_output_count}")
                print(f"  Busy Mask: 0x{s.busy_mask:08x}")
                print(f"  Busy Stuck: 0x{s.busy_stuck:08x}")
                print(f"Monitoring:")
                if not data:
                    print("  No active slots monitored.")
                for slot in sorted(data.keys()):
                    m = data[slot]
                    err = m.over_current_errors | m.under_current_errors
                    print(f"  Slot {slot:2d}: CTDB={m.ctdb_current_ma:6.1f} mA, Pwr=0x{m.power_enabled_mask:04x}, Err=0x{err:04x}{', L1 Active' if m.l1scaler_active else ''}")

            elif cmd == "slow_poll":
                data = await system.get_slow_poll()
                if not data:
                    print("No active slots configured.")
                for slot in sorted(data.keys()):
                    c = data[slot]
                    print(f"Slot {c.slot:2d} Config: FW=0x{c.firmware_version:04x}, Limits={c.current_limit_min_ma:.1f}-{c.current_limit_max_ma:.1f} mA, Trig=0x{c.trig_enabled_mask:04x}")

            elif cmd == "l1scalers":
                data = await system.get_l1_scalers()
                if not data:
                    print("No active slots polled.")
                for slot in sorted(data.keys()):
                    s = data[slot]
                    print(f"Slot {slot:2d}: L1A={s.l1a_slot_count:8d}")
                    print(f"  Ch L1 Counts: " + ", ".join([f"{c}" for c in s.l1_channel_counts]))

            elif cmd == "cfg":
                slot = int(parts[1])
                c = await system.get_ctdb_config(slot)
                print(f"Slot {c.slot} Configuration:")
                print(f"  Firmware:     0x{c.firmware_version:04x}")
                print(f"  Limits:       {c.current_limit_min_ma:.1f} - {c.current_limit_max_ma:.1f} mA")
                print(f"  Trigger Mask: 0x{c.trig_enabled_mask:04x}")
                print(f"  Trig Delays:  " + ", ".join([f"{d:.2f}" for d in c.trig_delays_ns]))

            elif cmd == "pwr":
                await system.set_channel_power_enabled(int(parts[1]), int(parts[2]), int(parts[3]) == 1)
                print("Power command sent.")
            elif cmd == "trig":
                await system.set_channel_trigger_enabled(int(parts[1]), int(parts[2]), int(parts[3]) == 1)
                print("Trigger command sent.")
            elif cmd == "trig_delay":
                await system.set_channel_trigger_delay(int(parts[1]), int(parts[2]), int(parts[3]))
                print("Trigger delay command sent.")
            elif cmd == "limits":
                await system.set_ctdb_limits(int(parts[1]), int(parts[2]), int(parts[3]))
                print("Current limits sent.")

            elif cmd == "artifact_status":
                aid = parts[1]
                st = await system.get_artifact_status(aid)
                name = "CTDB" if st.artifact_id == 0 else ("L2CB" if st.artifact_id == 1 else f"ID {st.artifact_id}")
                print(f"Artifact {st.artifact_id} ({name}) Status:")
                print(f"  Total Bytes: {st.total_bytes}")
                print(f"  CRC32:       0x{st.crc:08x}")
                print(f"  Validated:   {'YES' if st.is_valid else 'NO'}")

            elif cmd == "artifact_clear":
                aid = parts[1]
                await system.clear_artifact(aid)
                print(f"Artifact {aid} cleared.")

            elif cmd == "artifact_upload_raw_bytes":
                aid = parts[1]
                filepath = parts[2]
                addr = int(parts[3], 0) if len(parts) > 3 else 0
                with open(filepath, "rb") as f:
                    file_data = f.read()
                print(f"Uploading {len(file_data)} bytes to artifact '{aid}' starting at 0x{addr:08x}...")
                def on_progress(done, total):
                    pct = (done / total * 100) if total > 0 else 100
                    print(f"\r  Uploaded {done}/{total} bytes ({pct:.1f}%)", end="", flush=True)
                st = await system.upload_artifact(aid, file_data, starting_address=addr, progress_callback=on_progress)
                print()
                name = "CTDB" if st.artifact_id == 0 else ("L2CB" if st.artifact_id == 1 else f"ID {st.artifact_id}")
                print(f"Upload and verification complete for artifact {st.artifact_id} ({name})!")
                print(f"  Total Bytes: {st.total_bytes}")
                print(f"  CRC32:       0x{st.crc:08x}")
                print(f"  Validated:   {'YES' if st.is_valid else 'NO'}")

            elif cmd == "artifact_upload_mcs":
                aid = parts[1]
                filepath = parts[2]
                print(f"Parsing and uploading MCS file '{filepath}' to artifact '{aid}'...")
                def on_progress(done):
                    print(f"\r  Uploaded {done} bytes...", end="", flush=True)
                st = await system.upload_artifact_mcs(aid, filepath, progress_callback=on_progress)
                print()
                name = "CTDB" if st.artifact_id == 0 else ("L2CB" if st.artifact_id == 1 else f"ID {st.artifact_id}")
                print(f"MCS upload and verification complete for artifact {st.artifact_id} ({name})!")
                print(f"  Total Bytes: {st.total_bytes}")
                print(f"  CRC32:       0x{st.crc:08x}")
                print(f"  Validated:   {'YES' if st.is_valid else 'NO'}")

            elif cmd == "flash_ctdb":
                slot = int(parts[1])
                await system.flash_ctdb_firmware(slot)
                print(f"Flash CTDB command sent for slot {slot}.")

            elif cmd == "flash_l2cb":
                await system.flash_l2cb_firmware()
                print("Flash L2CB command sent.")

            else:
                print(f"Unknown command: {cmd}")

        except EOFError:
            break
        except IndexError:
            print("Missing arguments for command.")
        except Exception as e:
            print(f"Error: {e}")

    # Cleanup keepalive task
    keepalive_state["enabled"] = False
    if keepalive_state["task"]:
        keepalive_state["task"].cancel()
        try:
            await keepalive_state["task"]
        except asyncio.CancelledError:
            pass

    await system.disconnect()

if __name__ == "__main__":
    parser = argparse.ArgumentParser()
    parser.add_argument("--host", default="127.0.0.1")
    parser.add_argument("--port", type=int, default=4242)
    parser.add_argument("--keepalive", action="store_true", default=True, 
                        help="Enable keepalive messages (default: on)")
    parser.add_argument("--no-keepalive", action="store_false", dest="keepalive",
                        help="Disable keepalive messages")
    args = parser.parse_args()
    
    asyncio.run(run_cli(args.host, args.port, args.keepalive))
