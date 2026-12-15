"""
l2trig_asyncua_bridge.py

OPC UA Server Bridge for L2 Trigger System
Connects to an intermediary TCP server and exposes L2 trigger hardware control via OPC UA

Copyright 2026, Stephen Fegan <sfegan@llr.in2p3.fr>
Laboratoire Leprince-Ringuet, CNRS/IN2P3, Ecole Polytechnique, Institut Polytechnique de Paris
"""

import argparse
import asyncio
import datetime
import functools
import hmac
import logging
import signal
import sys
import time
from typing import Dict, Optional, List, Any, Tuple, Set

from asyncua import Server, ua
from asyncua.common.methods import uamethod
from asyncua.server.user_managers import UserManager, User, UserRole

from l2trig_api import (
    L2TriggerSystem,
    L2TCPServerError,
    L2TCPVersionMismatchError,
    L2CBStatus,
    CTDBMonitoringData,
    CTDBConfigData,
    VALID_SLOTS,
    CHANNELS_PER_SLOT,
    DEFAULT_PORT,
    CURRENT_FACTOR,
    L1DELAY_FACTOR,
    MCFDELAY_FACTOR,
    L1DEADTIME_FACTOR,
    LIMIT_MCF_THRESH,
    LIMIT_MCF_DELAY,
    LIMIT_L1_DEADTIME,
    LIMIT_TRIG_DELAY,
    LIMIT_CURR_CODE,
    LIMIT_BUSY_TIMEOUT,
    MAX_TRIG_DELAY_NS,
    MAX_CURRENT_MA,
    MAX_MCF_DELAY_NS,
    MAX_L1_DEADTIME_NS,
    _clip,
    current_ma_to_raw,
    delay_ns_to_raw,
    mcf_delay_ns_to_raw,
    l1_deadtime_ns_to_raw,
)

# ============================================================================
# Logging
# ============================================================================

_LOG_FORMAT = "%(asctime)s [%(levelname)s] %(name)s: %(message)s"

class _SuppressUaStatusCodeTracebacks(logging.Filter):
    """Downgrade OPC UA method-failure log records; strip their tracebacks."""
    def filter(self, record: logging.LogRecord) -> bool:
        if record.exc_info and isinstance(record.exc_info[1], ua.UaStatusCodeError):
            logger.warning("OPC UA method returned Bad status: %s", record.exc_info[1])
            return False
        return True

def _configure_logging(level: str, log_file: Optional[str]) -> None:
    formatter = logging.Formatter(_LOG_FORMAT)
    stdout_handler = logging.StreamHandler(sys.stdout)
    stdout_handler.setFormatter(formatter)
    handlers = [stdout_handler]
    if log_file:
        file_handler = logging.FileHandler(log_file)
        file_handler.setFormatter(formatter)
        handlers.append(file_handler)
    
    logging.basicConfig(level=level, handlers=handlers, force=True)
    logging.getLogger("asyncua.server.address_space").setLevel(logging.WARNING)
    logging.getLogger("asyncua.server.internal_server").setLevel(logging.WARNING)
    logging.getLogger("asyncua.server.uaprocessor").setLevel(logging.WARNING)
    logging.getLogger("asyncua.server.monitored_item_service").setLevel(logging.WARNING)
    logging.getLogger("asyncua.server.subscription_service").setLevel(logging.WARNING)
    logging.getLogger("asyncua.common.manage_nodes").setLevel(logging.WARNING)
    logging.getLogger("asyncua.server.address_space").addFilter(_SuppressUaStatusCodeTracebacks())

logger = logging.getLogger("cta.l2trigger.bridge")

def _report_errors(func):
    """Turn exceptions from a method body into the documented "ERROR: ..." result.

    Without this, a server-side error (e.g. a hardware timeout) or a lost TCP
    connection would surface as an OPC UA Bad status instead of a result string.
    Apply beneath @uamethod.
    """
    @functools.wraps(func)
    async def wrapper(*args, **kwargs):
        try:
            return await func(*args, **kwargs)
        except L2TCPServerError as e:
            logger.warning("%s failed: %s", func.__name__, e)
            return f"ERROR: {e.server_message}"
        except Exception as e:
            logger.warning("%s failed: %s", func.__name__, e)
            return f"ERROR: {e}"
    return wrapper

# ============================================================================
# Authentication
# ============================================================================

class _PasswordUserManager(UserManager):
    """Accept only sessions whose username/password match a configured user.

    Note: asyncua calls get_user() synchronously (it is not awaited), so this
    must be a plain method. An async method would return a coroutine object,
    which is never None, and every login would be accepted.
    """
    def __init__(self, users: Dict[str, str]):
        super().__init__()
        self._users = dict(users)

    def get_user(self, iserver, username=None, password=None, certificate=None):
        if username is None or password is None:
            return None  # anonymous or certificate sessions are not accepted
        expected = self._users.get(username)
        if expected is None:
            return None
        if not hmac.compare_digest(expected.encode("utf-8"), password.encode("utf-8")):
            return None
        return User(role=UserRole.User, name=username)

# ============================================================================
# OPC UA Server Bridge
# ============================================================================

class L2TriggerBridgeServer:
    """OPC UA Server Bridge for L2 Trigger System"""
    
    _DEFAULT_ROOT = "L2Trigger"
    _DEFAULT_MONITORING_PATH = "Monitoring"

    # (name, initial value, OPC UA variant type, description)
    _MONITORING_VARS = [
        ("device_host", "", ua.VariantType.String, "Host or IP of the TCP bridge server"),
        ("device_port", 0, ua.VariantType.UInt16, "Port of the TCP bridge server"),
        ("device_state", 0, ua.VariantType.Int32, "Device state: 0 if TCP connection down, 1 if connected with no modules powered, 2 if connected with at least one module powered"),
        ("device_connected", False, ua.VariantType.Boolean, "TCP connection state (True if connected)"),
        ("device_connection_uptime", 0.0, ua.VariantType.Double, "Time in milliseconds the TCP connection has been up"),
        ("device_connection_downtime", 0.0, ua.VariantType.Double, "Time in milliseconds the TCP connection has been down"),
        ("device_polling_interval", 0.0, ua.VariantType.Double, "Polling interval in milliseconds"),
        ("CrateFirmwareRevision", 0, ua.VariantType.UInt16, "L2CB board firmware version"),
        ("CrateUpTime", 0, ua.VariantType.UInt64, "L2CB uptime in nanoseconds"),
        ("CrateMCFEnabled", False, ua.VariantType.Boolean, "L2CB MCF enabled status"),
        ("CrateBusyGlitchFilterEnabled", False, ua.VariantType.Boolean, "L2CB busy glitch filter enabled"),
        ("CrateTIBTriggerBusyBlockEnabled", False, ua.VariantType.Boolean, "L2CB TIB trigger blocking enabled"),
        ("CrateClockSourceLocal", False, ua.VariantType.Boolean, "Clock/PPS source setting: True = local oscillator QOSC2 (test mode), False = TIB"),
        ("CrateL1ABackloopEnabled", False, ua.VariantType.Boolean, "L1A back-loop setting: True = L1A generated from the up-going trigger (test mode), False = L1A from the TIB"),
        ("CrateL1ABusySequenceEnabled", False, ua.VariantType.Boolean, "L1A / FEB-BUSY sequence: True = an L1A is forwarded only after the previous L1A's FEB-BUSY cycle completed within the BUSY timeout"),
        ("CrateBusyTimeout", 0.0, ua.VariantType.Double, "BUSY timeout in us (0-255): max time between an L1A and the FEB-BUSY"),
        ("CrateStatusRegister", 0, ua.VariantType.UInt16, "Raw L2CB STAT register"),
        ("CrateTIBBusyStuck", False, ua.VariantType.Boolean, "TIB is in (stuck) busy state"),
        ("CrateClockPPSAligned", False, ua.VariantType.Boolean, "CTDB clock pattern aligned to the PPS (after PLL lock)"),
        ("CratePPSPhaseError", False, ua.VariantType.Boolean, "A PPS arrived at an unexpected CTDB clock phase (latched until the next PLL lock)"),
        ("CrateClockOutputsRunning", False, ua.VariantType.Boolean, "CTDB clock/PPS outputs running (False = muted, e.g. during a clock switch-over or without a stable clock)"),
        ("CrateTIBClockLocked", False, ua.VariantType.Boolean, "TIB clock DCM and PLL locked"),
        ("CrateActiveClockSourceLocal", False, ua.VariantType.Boolean, "Active clock source: True = local oscillator QOSC2, False = TIB (follows CrateClockSourceLocal after the switch-over)"),
        ("CrateClockLockLost", False, ua.VariantType.Boolean, "No stable DCM/PLL lock for more than 200 ms (e.g. no TIB clock)"),
        ("CrateBusyTimeoutError", False, ua.VariantType.Boolean, "FEB-BUSY did not follow an L1A within the BUSY timeout (latched until cleared with ClearBusyTimeoutError)"),
        ("CrateMCFThreshold", 0, ua.VariantType.UInt16, "L2CB MCF threshold in modules (0-511)"),
        ("CrateMCFDelay", 0.0, ua.VariantType.Double, "L2CB MCF delay in ns"),
        ("CrateL1Deadtime", 0.0, ua.VariantType.Double, "L2CB L1 deadtime in ns"),
        ("CrateTIBCameraInputCount", 0, ua.VariantType.UInt32, "TIB trigger input counter (32-bit hardware)"),
        ("CrateTIBEventOutputCount", 0, ua.VariantType.UInt32, "TIB trigger output counter (32-bit hardware)"),
        ("CrateTIBCameraInputRate", 0.0, ua.VariantType.Double, "TIB camera input rate in Hz"),
        ("CrateTIBEventOutputRate", 0.0, ua.VariantType.Double, "TIB event output rate in Hz"),
        ("CrateNumMutableModules", 0, ua.VariantType.UInt16, "Total number of modules managed by this server"),
        ("CrateNumPoweredModules", 0, ua.VariantType.UInt16, "Total number of modules currently powered on"),
        ("CrateNumTriggerEnabledModules", 0, ua.VariantType.UInt16, "Total number of modules with trigger enabled"),
        ("BoardSlotId", [], ua.VariantType.UInt16, "List of crate slots enabled in this server"),
        ("BoardFirmwareRevision", [], ua.VariantType.UInt16, "CTDB firmware versions"),
        ("BoardBusyEnabled", [], ua.VariantType.Boolean, "BUSY enablement status per board"),
        ("BoardBusyStuckStatus", [], ua.VariantType.Boolean, "BUSY stuck status per board"),
        ("BoardBaseCurrent", [], ua.VariantType.Double, "CTDB board currents in mA"),
        ("BoardCurrentLimitMin", [], ua.VariantType.Double, "Current limit minimum in mA"),
        ("BoardCurrentLimitMax", [], ua.VariantType.Double, "Current limit maximum in mA"),
        ("ModulePowerEnabled", [], ua.VariantType.Boolean, "Module power enable status (flattened)"),
        ("ModuleCurrent", [], ua.VariantType.Double, "Channel current readings in mA (flattened)"),
        ("ModuleState", [], ua.VariantType.String, "Channel state strings (flattened)"),
        ("ModuleTriggerEnabled", [], ua.VariantType.Boolean, "Trigger enabled status (flattened)"),
        ("ModuleTriggerDelay", [], ua.VariantType.Double, "Trigger delay in ns (flattened)"),
        ("ModuleIsMutable", [], ua.VariantType.Boolean, "Flag whether module state can be modified (flattened)"),
        ("ModuleSlotId", [], ua.VariantType.UInt16, "Crate slot ID per module (flattened)"),
        ("ModuleChannelId", [], ua.VariantType.UInt16, "Crate channel ID per module (flattened)"),
        ("BoardL1AScalerCount", [], ua.VariantType.UInt32, "L1A scaler counts per board"),
        ("ModuleL1ScalerCount", [], ua.VariantType.UInt32, "L1 scaler counts per channel (flattened)"),
        ("SystemL1ScalerPollingEnabled", False, ua.VariantType.Boolean, "True while L1 scaler count polling is enabled"),
        ("BoardL1AScalerEnabled", [], ua.VariantType.Boolean, "L1 scaler enabled status per board"),
        ("ModuleL1ScalerEnabled", [], ua.VariantType.Boolean, "L1 scaler enabled status per module (flattened)"),
        ("CrateNumBoardL1AScalerEnabled", 0, ua.VariantType.UInt16, "Number of boards with L1 scalers enabled"),
    ]

    # Variables published from each poll, used to mark them stale when the
    # server rejects that poll (the connection is up but the data is not
    # being refreshed).
    _FAST_POLL_VARS = (
        "CrateFirmwareRevision", "CrateUpTime", "CrateMCFEnabled", "CrateBusyGlitchFilterEnabled",
        "CrateTIBTriggerBusyBlockEnabled", "CrateMCFThreshold", "CrateMCFDelay", "CrateL1Deadtime",
        "CrateTIBCameraInputCount", "CrateTIBEventOutputCount", "CrateTIBCameraInputRate",
        "CrateTIBEventOutputRate", "CrateNumPoweredModules", "BoardBusyEnabled", "BoardBusyStuckStatus",
        "BoardBaseCurrent", "ModuleCurrent", "ModuleState", "ModulePowerEnabled",
        "CrateClockSourceLocal", "CrateL1ABackloopEnabled", "CrateL1ABusySequenceEnabled",
        "CrateBusyTimeout", "CrateStatusRegister", "CrateTIBBusyStuck", "CrateClockPPSAligned",
        "CratePPSPhaseError", "CrateClockOutputsRunning", "CrateTIBClockLocked",
        "CrateActiveClockSourceLocal", "CrateClockLockLost", "CrateBusyTimeoutError",
        # L1 scaler enabled status comes from the fast poll's monitoring data
        "BoardL1AScalerEnabled", "ModuleL1ScalerEnabled", "CrateNumBoardL1AScalerEnabled",
        "SystemL1ScalerPollingEnabled",
    )
    _L1SCALER_COUNT_VARS = ("BoardL1AScalerCount", "ModuleL1ScalerCount")
    _SLOW_POLL_VARS = (
        "CrateNumTriggerEnabledModules", "BoardFirmwareRevision", "BoardCurrentLimitMin",
        "BoardCurrentLimitMax", "ModuleTriggerEnabled", "ModuleTriggerDelay",
    )

    def __init__(self,
                 device_host: str = "127.0.0.1",
                 device_port: int = DEFAULT_PORT,
                 variable_lifetime: float = 10.0,
                 opcua_endpoint: str = "opc.tcp://0.0.0.0:4840/l2trig/",
                 opcua_namespace: str = "http://cta-observatory.org/nectarcam/l2trig/",
                 opcua_root: str = "L2Trigger",
                 monitoring_path: str = None,
                 opcua_users: dict = None,
                 poll_interval: float = 1.0,
                 poll_ratio: int = 10,
                 reconnection_backoff_interval: float = 30.0,
                 tcp_connect_timeout: float = 5.0,
                 tcp_recv_timeout: float = 5.0,
                 enabled_slots: Optional[List[int]] = None,
                 immutable_channels: Optional[Set[Tuple[int, int]]] = None):
        
        self.device_host = device_host
        self.device_port = device_port
        self.variable_lifetime = variable_lifetime
        self.reconnection_backoff_interval = reconnection_backoff_interval
        self.endpoint = opcua_endpoint
        self.namespace_uri = opcua_namespace
        self.opcua_root = opcua_root
        self.monitoring_path = monitoring_path or self._DEFAULT_MONITORING_PATH
        self.opcua_users = opcua_users or {}
        self.poll_interval = poll_interval
        self.poll_ratio = poll_ratio
        self.immutable_channels = immutable_channels or set()
        
        self.active_slots = sorted(enabled_slots) if enabled_slots else sorted(VALID_SLOTS)
        self.nmodules = sum(1 for slot in self.active_slots 
                            for ch in range(1, CHANNELS_PER_SLOT + 1) 
                            if (slot, ch) not in self.immutable_channels)

        # TCP API client with configurable timeouts
        self.tcp_connect_timeout = tcp_connect_timeout
        self.tcp_recv_timeout = tcp_recv_timeout
        self.system = L2TriggerSystem(host=device_host, port=device_port,
                                      connect_timeout=tcp_connect_timeout,
                                      recv_timeout=tcp_recv_timeout)
        
        # Pre-calculate ModuleIsMutable, ModuleSlotId and ModuleChannelId vectors
        self._module_is_mutable = []
        self._module_slot_id = []
        self._module_channel_id = []
        for slot in self.active_slots:
            for ch in range(1, CHANNELS_PER_SLOT + 1):
                self._module_is_mutable.append((slot, ch) not in self.immutable_channels)
                self._module_slot_id.append(slot)
                self._module_channel_id.append(ch)

        # Configure TCP server configuration mask
        self._immutable_masks = {}
        for slot, ch in self.immutable_channels:
            if slot not in self._immutable_masks:
                self._immutable_masks[slot] = 0
            self._immutable_masks[slot] |= (1 << ch)

        # OPC UA server. Authentication is optional: with no users configured the
        # server accepts anonymous sessions (the NectarCAM default); with users
        # configured only matching username/password sessions are accepted.
        self.server = Server(user_manager=_PasswordUserManager(self.opcua_users) if self.opcua_users else None)
        self.namespace_idx = None
        self._vars: Dict[str, Tuple[Any, ua.VariantType]] = {}
        # Last value and source timestamp written to each variable (see _mark_stale)
        self._last_values: Dict[str, Tuple[Any, Optional[datetime.datetime]]] = {}
        
        # Connection tracking
        self._connected = False
        self._last_connected_state = False
        self._state_change_time = time.monotonic()
        self._last_contact: Optional[float] = None
        self._next_reconnect: float = 0.0
        self._reconnect_delay: float = 1.0
        
        # Tasks
        self._update_task: Optional[asyncio.Task] = None
        self._watchdog_task: Optional[asyncio.Task] = None
        self._running = False
        self._lock = asyncio.Lock()
        self._poll_event = asyncio.Event()
        self._last_fast_poll_time: Optional[datetime.datetime] = None
        self._last_slow_poll_time: Optional[datetime.datetime] = None
        # Monotonic times of the last successful poll of each kind, for stale status
        self._fast_poll_ok: Optional[float] = None
        self._l1scaler_poll_ok: Optional[float] = None
        self._slow_poll_ok: Optional[float] = None

        # Stats
        self._powered_count = 0
        self._enabled_count = 0
        
        # TIB counter tracking
        self._last_tib_in = 0
        self._last_tib_out = 0
        self._last_rate_time = None
        self._tib_in_rate_ema = 0.0
        self._tib_out_rate_ema = 0.0

        # L1 Scaler tracking
        self._l1scalers_were_active = False

    def _module_to_slot_channel(self, module: int) -> Tuple[int, int]:
        max_module = len(self.active_slots) * CHANNELS_PER_SLOT
        if not 1 <= module <= max_module:
            raise ValueError(f"Module number {module} out of range (1-{max_module})")
        slot_idx = (module - 1) // CHANNELS_PER_SLOT
        slot = self.active_slots[slot_idx]
        channel = (module - 1) % CHANNELS_PER_SLOT + 1
        return slot, channel

    def _get_status_code(self) -> ua.StatusCode:
        now = time.monotonic()
        if self._connected:
            return ua.StatusCode(ua.StatusCodes.Good)
        if self._last_contact is None:
            return ua.StatusCode(ua.StatusCodes.BadWaitingForInitialData)
        if now - self._last_contact < self.variable_lifetime:
            return ua.StatusCode(ua.StatusCodes.UncertainLastUsableValue)
        return ua.StatusCode(ua.StatusCodes.BadNoCommunication)

    def _stale_status_code(self, last_ok: Optional[float]) -> ua.StatusCode:
        """Status for values whose poll was rejected by the server while connected."""
        if last_ok is None:
            return ua.StatusCode(ua.StatusCodes.BadWaitingForInitialData)
        if time.monotonic() - last_ok < self.variable_lifetime:
            return ua.StatusCode(ua.StatusCodes.UncertainLastUsableValue)
        return ua.StatusCode(ua.StatusCodes.BadDeviceFailure)

    async def _mark_stale(self, names, last_ok: Optional[float]):
        """Republish variables with their last value and timestamp but a stale status."""
        # Uses the values cached by _set_var: reading them back from the node
        # does not work once the status is Bad, as the value is then dropped.
        status = self._stale_status_code(last_ok)
        for name in names:
            if name in self._last_values:
                value, timestamp = self._last_values[name]
                await self._set_var(name, value, timestamp, status)

    async def _ensure_connected(self):
        """Ensure TCP connection is established and configured"""
        if self.system.writer and not self.system.writer.transport.is_closing():
            return True
            
        now = time.monotonic()
        if now < self._next_reconnect:
            return False
            
        try:
            await self.system.connect()
            await self.system.set_config(self.active_slots, self._immutable_masks)
            logger.info("TCP server connected and configured (connect: %0.1fs, recv: %0.1fs timeout)",
                       self.tcp_connect_timeout, self.tcp_recv_timeout)
            self._connected = True
            self._last_contact = now
            self._poll_event.set()
            self._reconnect_delay = 1.0
            self._l1scalers_were_active = True  # force scaler poll on first cycle after reconnect
            return True
        except Exception as e:
            if isinstance(e, L2TCPVersionMismatchError):
                logger.error(f"Cannot use TCP server: {e}")
            elif isinstance(e, asyncio.TimeoutError):
                logger.warning(f"TCP connection timeout: {e} (connect: {self.tcp_connect_timeout}s)")
            else:
                logger.warning(f"Failed to connect to TCP server: {e}")
            # Close any half-established connection (e.g. connected but not
            # configured), so the next attempt starts again from scratch rather
            # than finding an open socket and skipping configuration.
            try:
                await self.system.disconnect()
            except Exception:
                pass
            self._connected = False
            self._next_reconnect = now + self._reconnect_delay
            self._reconnect_delay = min(self._reconnect_delay * 2, self.reconnection_backoff_interval)
            return False

    async def init(self):
        await self.server.init(shelf_file=None)
        self.server.set_endpoint(self.endpoint)
        self.server.set_server_name("L2 Trigger System OPC UA Bridge")

        if self.opcua_users:
            # Only advertise and accept username/password tokens: anonymous
            # sessions are rejected before reaching the user manager.
            self.server.set_identity_tokens([ua.UserNameIdentityToken])
            logger.info("OPC UA authentication enabled for %d user(s); anonymous access disabled",
                        len(self.opcua_users))
        else:
            logger.info("OPC UA authentication disabled; anonymous access allowed")

        self.namespace_idx = await self.server.register_namespace(self.namespace_uri)

        # Initial connection attempt
        await self._ensure_connected()
        
        await self._create_address_space()
        
        now = datetime.datetime.now(datetime.timezone.utc)
        await self._set_var("device_host", self.device_host, now)
        await self._set_var("device_port", self.device_port, now)
        await self._set_var("device_polling_interval", self.poll_interval * 1000.0, now)
        await self._set_var("BoardSlotId", self.active_slots, now)
        await self._set_var("CrateNumMutableModules", self.nmodules, now)
        await self._set_var("ModuleIsMutable", self._module_is_mutable, now)
        await self._set_var("ModuleSlotId", self._module_slot_id, now)
        await self._set_var("ModuleChannelId", self._module_channel_id, now)

        logger.info(f"OPC UA Bridge initialized at {self.endpoint}")

    @staticmethod
    def _arg(name: str, variant_type: ua.VariantType, description: str = "") -> ua.Argument:
        arg = ua.Argument()
        arg.Name = name
        arg.DataType = ua.NodeId(int(variant_type))
        arg.ValueRank = -1
        arg.ArrayDimensions = []
        arg.Description = ua.LocalizedText(description or name)
        return arg

    async def _set_node_description(self, node, text: str):
        await node.write_attribute(
            ua.AttributeIds.Description,
            ua.DataValue(ua.Variant(ua.LocalizedText(text), ua.VariantType.LocalizedText))
        )

    async def _create_address_space(self):
        idx = self.namespace_idx
        components = self.opcua_root.split(".")
        node_id_prefix = ""
        parent = self.server.nodes.objects
        for component in components:
            node_id_prefix = f"{node_id_prefix}.{component}" if node_id_prefix else component
            parent = await parent.add_object(
                ua.NodeId(node_id_prefix, idx),
                ua.QualifiedName(component, idx)
            )
        root_obj = parent
        await self._set_node_description(root_obj, "Root object for the L2 Trigger System bridge.")

        mon_node_id = f"{self.opcua_root}.{self.monitoring_path}"
        mon_obj = await root_obj.add_object(
            ua.NodeId(mon_node_id, idx),
            ua.QualifiedName(self.monitoring_path, idx)
        )
        await self._set_node_description(mon_obj, "Folder containing real-time monitoring.")
        
        fast_vars = {
            "device_state", "device_connected", "device_connection_uptime", "device_connection_downtime",
            "CrateFirmwareRevision", "CrateUpTime",
            "CrateMCFEnabled", "CrateBusyGlitchFilterEnabled", "CrateTIBTriggerBusyBlockEnabled",
            "CrateMCFThreshold", "CrateMCFDelay", "CrateL1Deadtime",
            "CrateTIBCameraInputCount", "CrateTIBEventOutputCount",
            "CrateTIBCameraInputRate", "CrateTIBEventOutputRate",
            "CrateNumPoweredModules", "CrateNumTriggerEnabledModules", "BoardBaseCurrent",
            "ModuleCurrent", "ModuleState", "ModulePowerEnabled",
            "BoardL1AScalerCount", "ModuleL1ScalerCount",
            "SystemL1ScalerPollingEnabled",
            "BoardL1AScalerEnabled", "ModuleL1ScalerEnabled", "CrateNumBoardL1AScalerEnabled"
        } | set(self._FAST_POLL_VARS)
        fast_interval = float(self.poll_interval * 1000)
        slow_interval = float(self.poll_interval * self.poll_ratio * 1000)

        for name, initial, vtype, description in self._MONITORING_VARS:
            var_node_id = f"{mon_node_id}.{name}"
            
            # Determine ValueRank and ArrayDimensions
            value_rank = ua.ValueRank.Scalar
            array_dims = []
            
            if isinstance(initial, list):
                value_rank = ua.ValueRank.OneDimension
                if "Module" in name:
                    array_dims = [len(self.active_slots) * CHANNELS_PER_SLOT]
                elif "Board" in name or name == "BoardSlotId":
                    array_dims = [len(self.active_slots)]
            
            var = await mon_obj.add_variable(
                ua.NodeId(var_node_id, idx),
                ua.QualifiedName(name, idx),
                initial,
                varianttype=vtype
            )
            await var.set_read_only()
            await self._set_node_description(var, description)
            
            # Set ValueRank and ArrayDimensions
            await var.write_attribute(ua.AttributeIds.ValueRank, ua.DataValue(ua.Variant(value_rank, ua.VariantType.Int32)))
            if array_dims:
                await var.write_attribute(ua.AttributeIds.ArrayDimensions, ua.DataValue(ua.Variant(array_dims, ua.VariantType.UInt32)))

            interval = fast_interval if name in fast_vars else (0.0 if name in ("device_host", "device_port", "device_polling_interval", "BoardSlotId", "ModuleIsMutable", "ModuleSlotId", "ModuleChannelId") else slow_interval)
            await var.write_attribute(ua.AttributeIds.MinimumSamplingInterval, ua.DataValue(interval))
            self._vars[name] = (var, vtype)

        await self._create_methods(root_obj, idx)

    async def _create_methods(self, parent, idx):
        def method_node_id(name): return ua.NodeId(f"{self.opcua_root}.{name}", idx)
        a = self._arg

        async def add_described_method(name, func, inputs=None, outputs=None):
            node = await parent.add_method(method_node_id(name), ua.QualifiedName(name, idx), func, inputs or [], 
                                          outputs or [a("result", ua.VariantType.String, "Result message")])
            if func.__doc__: await self._set_node_description(node, func.__doc__.strip())
            return node

        @uamethod
        @_report_errors
        async def reset_tib_event_count(parent_node):
            """Reset the hardware TIB event counter."""
            logger.info("Resetting TIB event counter")
            async with self._lock: 
                if not await self._ensure_connected(): return "ERROR: Device not connected"
                await self.system.reset_tib_event_count()
                self._tib_in_rate_ema = 0.0
                self._tib_out_rate_ema = 0.0
                self._last_rate_time = None
            return "OK: TIB event count reset"
        await add_described_method("ResetTIBEventCount", reset_tib_event_count)

        @uamethod
        @_report_errors
        async def set_all_busy_enabled(parent_node, enabled: bool):
            """Enable or disable BUSY contribution for all active slots."""
            logger.info(f"Setting all busy enablement to {enabled}")
            async with self._lock:
                if not await self._ensure_connected(): return "ERROR: Device not connected"
                # Use the validated slot mask from the server config
                mask = self.system.active_mask if enabled else 0
                await self.system.set_busy_enable_mask(mask)
            return f"OK: All busy contribution {'enabled' if enabled else 'disabled'}"
        await add_described_method("SetAllBusyEnabled", set_all_busy_enabled, inputs=[a("enabled", ua.VariantType.Boolean)])

        @uamethod
        @_report_errors
        async def set_board_busy_enabled(parent_node, board: int, enabled: bool):
            """Enable or disable BUSY contribution for a specific board index."""
            if not 1 <= board <= len(self.active_slots): return f"ERROR: Board index {board} out of range"
            slot = self.active_slots[board - 1]
            logger.info(f"Setting busy enablement for board {board} (slot {slot}) to {enabled}")
            async with self._lock:
                if not await self._ensure_connected(): return "ERROR: Device not connected"
                await self.system.set_busy_enable_slot(slot, enabled)
            return f"OK: Board {board} busy contribution {'enabled' if enabled else 'disabled'}"
        await add_described_method("SetBoardBusyEnabled", set_board_busy_enabled, 
                                   inputs=[a("board", ua.VariantType.Int32), a("enabled", ua.VariantType.Boolean)])

        @uamethod
        @_report_errors
        async def set_slot_busy_enabled(parent_node, slot: int, enabled: bool):
            """Enable or disable BUSY contribution for a specific slot ID."""
            if slot not in self.active_slots: return f"ERROR: Slot {slot} not active"
            logger.info(f"Setting busy enablement for slot {slot} to {enabled}")
            async with self._lock:
                if not await self._ensure_connected(): return "ERROR: Device not connected"
                await self.system.set_busy_enable_slot(slot, enabled)
            return f"OK: Slot {slot} busy contribution {'enabled' if enabled else 'disabled'}"
        await add_described_method("SetSlotBusyEnabled", set_slot_busy_enabled, 
                                   inputs=[a("slot", ua.VariantType.Int16), a("enabled", ua.VariantType.Boolean)])

        @uamethod
        @_report_errors
        async def emergency_shutdown(parent_node):
            """Immediately disable all power channels."""
            logger.warning("Emergency shutdown called")
            async with self._lock: 
                if not await self._ensure_connected(): return "ERROR: Device not connected"
                await self.system.emergency_shutdown()
            return "OK: Emergency shutdown complete"
        await add_described_method("EmergencyShutdown", emergency_shutdown)

        @uamethod
        @_report_errors
        async def set_all_power_enabled(parent_node, enabled: bool):
            """Global control to enable or disable power for all modules using a ramp."""
            logger.info(f"Setting all power to {enabled}")
            async with self._lock: 
                if not await self._ensure_connected(): return "ERROR: Device not connected"
                await self.system.ramp_power(enabled)
            return f"OK: All power {'enable' if enabled else 'disable'} ramp triggered"
        await add_described_method("SetAllPowerEnabled", set_all_power_enabled, inputs=[a("enabled", ua.VariantType.Boolean)])

        @uamethod
        @_report_errors
        async def set_module_power(parent_node, module: int, enabled: bool):
            """Enable or disable power for a specific module."""
            try: slot, channel = self._module_to_slot_channel(module)
            except ValueError as e: return f"ERROR: {e}"
            if (slot, channel) in self.immutable_channels: return f"ERROR: Module {module} is immutable"
            logger.info(f"Setting power for module {module} to {enabled}")
            async with self._lock: 
                if not await self._ensure_connected(): return "ERROR: Device not connected"
                await self.system.set_channel_power_enabled(slot, channel, enabled)
            return f"OK: Module {module} {'enabled' if enabled else 'disabled'}"
        await add_described_method("SetModulePowerEnabled", set_module_power, 
                                   inputs=[a("module", ua.VariantType.Int32), a("enabled", ua.VariantType.Boolean)])

        @uamethod
        @_report_errors
        async def set_slot_channel_power(parent_node, slot: int, channel: int, enabled: bool):
            """Enable or disable power for a specific module by slot and channel."""
            if slot not in self.active_slots: return f"ERROR: Slot {slot} not active"
            if not 1 <= channel <= CHANNELS_PER_SLOT: return f"ERROR: Channel {channel} out of range"
            if (slot, channel) in self.immutable_channels: return f"ERROR: Slot {slot} Channel {channel} is immutable"
            logger.info(f"Setting power for S{slot}C{channel} to {enabled}")
            async with self._lock: 
                if not await self._ensure_connected(): return "ERROR: Device not connected"
                await self.system.set_channel_power_enabled(slot, channel, enabled)
            return f"OK: Slot {slot} Channel {channel} {'enabled' if enabled else 'disabled'}"
        await add_described_method("SetSlotChannelPowerEnabled", set_slot_channel_power, 
                                   inputs=[a("slot", ua.VariantType.Int16), a("channel", ua.VariantType.Int16), a("enabled", ua.VariantType.Boolean)])

        @uamethod
        @_report_errors
        async def set_board_current_limits(parent_node, board: int, min_ma: float, max_ma: float):
            """Configure current limits for an entire CTDB board."""
            if not 1 <= board <= len(self.active_slots): return f"ERROR: Board index {board} out of range"
            slot = self.active_slots[board - 1]
            min_raw, warn_min = current_ma_to_raw(min_ma)
            max_raw, warn_max = current_ma_to_raw(max_ma)
            async with self._lock: 
                if not await self._ensure_connected(): return "ERROR: Device not connected"
                await self.system.set_ctdb_limits(slot, min_raw, max_raw)
                self._poll_event.set()
            return f"OK: Board {board} limits set{warn_min}{warn_max}"
        await add_described_method("SetBoardCurrentLimits", set_board_current_limits,
                                   inputs=[a("board", ua.VariantType.Int32), a("min_ma", ua.VariantType.Double), a("max_ma", ua.VariantType.Double)])

        @uamethod
        @_report_errors
        async def set_slot_current_limits(parent_node, slot: int, min_ma: float, max_ma: float):
            """Configure current limits for an entire CTDB board by slot ID."""
            if slot not in self.active_slots: return f"ERROR: Slot {slot} not active"
            min_raw, warn_min = current_ma_to_raw(min_ma)
            max_raw, warn_max = current_ma_to_raw(max_ma)
            async with self._lock: 
                if not await self._ensure_connected(): return "ERROR: Device not connected"
                await self.system.set_ctdb_limits(slot, min_raw, max_raw)
                self._poll_event.set()
            return f"OK: Slot {slot} limits set{warn_min}{warn_max}"
        await add_described_method("SetSlotCurrentLimits", set_slot_current_limits,
                                   inputs=[a("slot", ua.VariantType.Int16), a("min_ma", ua.VariantType.Double), a("max_ma", ua.VariantType.Double)])

        @uamethod
        @_report_errors
        async def set_module_trigger_enabled(parent_node, module: int, enabled: bool):
            """Enable or disable trigger for a specific module."""
            try: slot, channel = self._module_to_slot_channel(module)
            except ValueError as e: return f"ERROR: {e}"
            if (slot, channel) in self.immutable_channels: return f"ERROR: Module {module} is immutable"
            async with self._lock: 
                if not await self._ensure_connected(): return "ERROR: Device not connected"
                await self.system.set_channel_trigger_enabled(slot, channel, enabled)
                self._poll_event.set()
            return f"OK: Module {module} trigger {'enabled' if enabled else 'disabled'}"
        await add_described_method("SetModuleTriggerEnabled", set_module_trigger_enabled,
                                   inputs=[a("module", ua.VariantType.Int32), a("enabled", ua.VariantType.Boolean)])

        @uamethod
        @_report_errors
        async def set_slot_channel_trigger_enabled(parent_node, slot: int, channel: int, enabled: bool):
            """Enable or disable trigger for a specific module by slot and channel."""
            if slot not in self.active_slots: return f"ERROR: Slot {slot} not active"
            if not 1 <= channel <= CHANNELS_PER_SLOT: return f"ERROR: Channel {channel} out of range"
            if (slot, channel) in self.immutable_channels: return f"ERROR: Slot {slot} Channel {channel} is immutable"
            async with self._lock: 
                if not await self._ensure_connected(): return "ERROR: Device not connected"
                await self.system.set_channel_trigger_enabled(slot, channel, enabled)
                self._poll_event.set()
            return f"OK: Slot {slot} Channel {channel} trigger {'enabled' if enabled else 'disabled'}"
        await add_described_method("SetSlotChannelTriggerEnabled", set_slot_channel_trigger_enabled,
                                   inputs=[a("slot", ua.VariantType.Int16), a("channel", ua.VariantType.Int16), a("enabled", ua.VariantType.Boolean)])

        @uamethod
        @_report_errors
        async def set_module_trigger_delay(parent_node, module: int, delay_ns: float):
            """Set trigger delay for a module."""
            try: slot, channel = self._module_to_slot_channel(module)
            except ValueError as e: return f"ERROR: {e}"
            if (slot, channel) in self.immutable_channels: return f"ERROR: Module {module} is immutable"
            raw, warn = delay_ns_to_raw(delay_ns)
            async with self._lock: 
                if not await self._ensure_connected(): return "ERROR: Device not connected"
                await self.system.set_channel_trigger_delay(slot, channel, raw)
                self._poll_event.set()
            return f"OK: Module {module} delay set{warn}"
        await add_described_method("SetModuleTriggerDelay", set_module_trigger_delay,
                                   inputs=[a("module", ua.VariantType.Int32), a("delay_ns", ua.VariantType.Double)])

        @uamethod
        @_report_errors
        async def set_slot_channel_trigger_delay(parent_node, slot: int, channel: int, delay_ns: float):
            """Set trigger delay for a module by slot and channel."""
            if slot not in self.active_slots: return f"ERROR: Slot {slot} not active"
            if not 1 <= channel <= CHANNELS_PER_SLOT: return f"ERROR: Channel {channel} out of range"
            if (slot, channel) in self.immutable_channels: return f"ERROR: Slot {slot} Channel {channel} is immutable"
            raw, warn = delay_ns_to_raw(delay_ns)
            async with self._lock: 
                if not await self._ensure_connected(): return "ERROR: Device not connected"
                await self.system.set_channel_trigger_delay(slot, channel, raw)
                self._poll_event.set()
            return f"OK: Slot {slot} Channel {channel} delay set{warn}"
        await add_described_method("SetSlotChannelTriggerDelay", set_slot_channel_trigger_delay,
                                   inputs=[a("slot", ua.VariantType.Int16), a("channel", ua.VariantType.Int16), a("delay_ns", ua.VariantType.Double)])

        @uamethod
        @_report_errors
        async def set_all_trigger_enabled(parent_node, enabled: bool):
            """Enable or disable triggers for all modules."""
            async with self._lock:
                if not await self._ensure_connected(): return "ERROR: Device not connected"
                await self.system.set_all_trigger_enabled(enabled)
                self._poll_event.set()
            return "OK: All triggers updated"
        await add_described_method("SetAllTriggerEnabled", set_all_trigger_enabled, inputs=[a("enabled", ua.VariantType.Boolean)])

        @uamethod
        @_report_errors
        async def set_all_trigger_delay(parent_node, delay_ns: float):
            """Apply uniform trigger delay to all modules."""
            raw, warn = delay_ns_to_raw(delay_ns)
            async with self._lock:
                if not await self._ensure_connected(): return "ERROR: Device not connected"
                await self.system.set_all_trigger_delay(raw)
                self._poll_event.set()
            return f"OK: All delays updated{warn}"
        await add_described_method("SetAllTriggerDelay", set_all_trigger_delay, inputs=[a("delay_ns", ua.VariantType.Double)])

        @uamethod
        @_report_errors
        async def set_mcf_enabled(parent_node, enabled: bool):
            async with self._lock: 
                if not await self._ensure_connected(): return "ERROR: Device not connected"
                await self.system.set_mcf_enabled(enabled)
            return "OK"
        await add_described_method("SetMCFEnabled", set_mcf_enabled, inputs=[a("enabled", ua.VariantType.Boolean)])

        @uamethod
        @_report_errors
        async def set_busy_glitch_filter_enabled(parent_node, enabled: bool):
            async with self._lock: 
                if not await self._ensure_connected(): return "ERROR: Device not connected"
                await self.system.set_glitch_filter_enabled(enabled)
            return "OK"
        await add_described_method("SetBusyGlitchFilterEnabled", set_busy_glitch_filter_enabled, inputs=[a("enabled", ua.VariantType.Boolean)])

        @uamethod
        @_report_errors
        async def set_tib_trigger_busy_block_enabled(parent_node, enabled: bool):
            async with self._lock: 
                if not await self._ensure_connected(): return "ERROR: Device not connected"
                await self.system.set_tib_block_enabled(enabled)
            return "OK"
        await add_described_method("SetTIBTriggerBusyBlockEnabled", set_tib_trigger_busy_block_enabled, inputs=[a("enabled", ua.VariantType.Boolean)])

        @uamethod
        @_report_errors
        async def set_clock_source_local(parent_node, local: bool):
            """Select the clock/PPS source: True = local oscillator QOSC2 (test mode, e.g. without a TIB), False = TIB. The CTDB clock and PPS outputs are muted during the switch-over (up to about 1.1 s)."""
            logger.warning(f"Setting clock source to {'LOCAL oscillator (test mode)' if local else 'TIB'}")
            async with self._lock:
                if not await self._ensure_connected(): return "ERROR: Device not connected"
                await self.system.set_clock_source_local(local)
            if local:
                return "OK: Clock source set to LOCAL oscillator (TEST MODE); clock/PPS muted during switch-over"
            return "OK: Clock source set to TIB; clock/PPS muted during switch-over"
        await add_described_method("SetClockSourceLocal", set_clock_source_local, inputs=[a("local", ua.VariantType.Boolean)])

        @uamethod
        @_report_errors
        async def set_l1a_backloop_enabled(parent_node, enabled: bool):
            """Enable or disable the L1A back-loop: when enabled the L1A to the CTDBs is generated from the up-going trigger instead of the TIB (test mode)."""
            logger.warning(f"Setting L1A back-loop to {'ENABLED (test mode)' if enabled else 'disabled'}")
            async with self._lock:
                if not await self._ensure_connected(): return "ERROR: Device not connected"
                await self.system.set_l1a_backloop_enabled(enabled)
            return "OK: L1A back-loop ENABLED (TEST MODE)" if enabled else "OK: L1A back-loop disabled"
        await add_described_method("SetL1ABackloopEnabled", set_l1a_backloop_enabled, inputs=[a("enabled", ua.VariantType.Boolean)])

        @uamethod
        @_report_errors
        async def set_l1a_busy_sequence_enabled(parent_node, enabled: bool):
            """Enable or disable the L1A / FEB-BUSY sequence: when enabled an L1A is forwarded only if FEB-BUSY is off and the previous L1A's FEB-BUSY came on within the BUSY timeout and went off again."""
            async with self._lock:
                if not await self._ensure_connected(): return "ERROR: Device not connected"
                await self.system.set_l1a_busy_sequence_enabled(enabled)
            return f"OK: L1A busy sequence {'enabled' if enabled else 'disabled'}"
        await add_described_method("SetL1ABusySequenceEnabled", set_l1a_busy_sequence_enabled, inputs=[a("enabled", ua.VariantType.Boolean)])

        @uamethod
        @_report_errors
        async def set_busy_timeout(parent_node, timeout_us: float):
            """Set the BUSY timeout in us (0-255, 1 us steps): the maximum time between an L1A and the FEB-BUSY."""
            raw, warn = _clip(round(timeout_us), LIMIT_BUSY_TIMEOUT, "timeout_us", " us", 1.0)
            async with self._lock:
                if not await self._ensure_connected(): return "ERROR: Device not connected"
                await self.system.set_busy_timeout(raw)
            return f"OK{warn}"
        await add_described_method("SetBusyTimeout", set_busy_timeout, inputs=[a("timeout_us", ua.VariantType.Double)])

        @uamethod
        @_report_errors
        async def clear_busy_timeout_error(parent_node):
            """Clear the latched BUSY timeout error flag (CrateBusyTimeoutError)."""
            async with self._lock:
                if not await self._ensure_connected(): return "ERROR: Device not connected"
                await self.system.clear_busy_timeout_error()
            return "OK: BUSY timeout error cleared"
        await add_described_method("ClearBusyTimeoutError", clear_busy_timeout_error)

        @uamethod
        @_report_errors
        async def set_mcf_delay(parent_node, delay: float):
            raw, warn = mcf_delay_ns_to_raw(delay)
            async with self._lock: 
                if not await self._ensure_connected(): return "ERROR: Device not connected"
                await self.system.set_mcf_delay(raw)
            return f"OK{warn}"
        await add_described_method("SetMCFDelay", set_mcf_delay, inputs=[a("delay", ua.VariantType.Double)])

        @uamethod
        @_report_errors
        async def set_mcf_threshold(parent_node, threshold: int):
            raw, warn = _clip(threshold, LIMIT_MCF_THRESH, "threshold", "", 1.0)
            async with self._lock: 
                if not await self._ensure_connected(): return "ERROR: Device not connected"
                await self.system.set_mcf_threshold(raw)
            return f"OK{warn}"
        await add_described_method("SetMCFThreshold", set_mcf_threshold, inputs=[a("threshold", ua.VariantType.Int16)])

        @uamethod
        @_report_errors
        async def set_l1_deadtime(parent_node, deadtime: float):
            raw, warn = l1_deadtime_ns_to_raw(deadtime)
            async with self._lock: 
                if not await self._ensure_connected(): return "ERROR: Device not connected"
                await self.system.set_l1_deadtime(raw)
            return f"OK{warn}"
        await add_described_method("SetL1Deadtime", set_l1_deadtime, inputs=[a("deadtime", ua.VariantType.Double)])

        @uamethod
        @_report_errors
        async def set_module_is_immutable(parent_node, module: int, immutable: bool):
            """Set whether a module is immutable (protected from changes)."""
            try: slot, channel = self._module_to_slot_channel(module)
            except ValueError as e: return f"ERROR: {e}"
            
            async with self._lock:
                if immutable:
                    self.immutable_channels.add((slot, channel))
                else:
                    self.immutable_channels.discard((slot, channel))
                
                # Update _immutable_masks
                self._immutable_masks = {}
                for s, ch in self.immutable_channels:
                    if s not in self._immutable_masks:
                        self._immutable_masks[s] = 0
                    self._immutable_masks[s] |= (1 << ch)
                
                # Update derived attributes
                self.nmodules = sum(1 for slot in self.active_slots 
                                    for ch in range(1, CHANNELS_PER_SLOT + 1) 
                                    if (slot, ch) not in self.immutable_channels)
                
                self._module_is_mutable = []
                for s in self.active_slots:
                    for ch in range(1, CHANNELS_PER_SLOT + 1):
                        self._module_is_mutable.append((s, ch) not in self.immutable_channels)
                
                # Reconfigure backend
                if await self._ensure_connected():
                    await self.system.set_config(self.active_slots, self._immutable_masks)
                
                # Update OPC UA variables
                now = datetime.datetime.now(datetime.timezone.utc)
                await self._set_var("CrateNumMutableModules", self.nmodules, now)
                await self._set_var("ModuleIsMutable", self._module_is_mutable, now)
                
                self._poll_event.set()
                
            return f"OK: Module {module} is now {'immutable' if immutable else 'mutable'}"
        await add_described_method("SetModuleIsImmutable", set_module_is_immutable,
                                   inputs=[a("module", ua.VariantType.Int32), a("immutable", ua.VariantType.Boolean)])

        @uamethod
        @_report_errors
        async def set_slot_channel_is_immutable(parent_node, slot: int, channel: int, immutable: bool):
            """Set whether a module is immutable (protected from changes) by slot and channel."""
            if slot not in self.active_slots: return f"ERROR: Slot {slot} not active"
            if not 1 <= channel <= CHANNELS_PER_SLOT: return f"ERROR: Channel {channel} out of range"
            
            async with self._lock:
                if immutable:
                    self.immutable_channels.add((slot, channel))
                else:
                    self.immutable_channels.discard((slot, channel))
                
                # Update _immutable_masks
                self._immutable_masks = {}
                for s, ch in self.immutable_channels:
                    if s not in self._immutable_masks:
                        self._immutable_masks[s] = 0
                    self._immutable_masks[s] |= (1 << ch)
                
                # Update derived attributes
                self.nmodules = sum(1 for slot in self.active_slots 
                                    for ch in range(1, CHANNELS_PER_SLOT + 1) 
                                    if (slot, ch) not in self.immutable_channels)
                
                self._module_is_mutable = []
                for s in self.active_slots:
                    for ch in range(1, CHANNELS_PER_SLOT + 1):
                        self._module_is_mutable.append((s, ch) not in self.immutable_channels)
                
                # Reconfigure backend
                if await self._ensure_connected():
                    await self.system.set_config(self.active_slots, self._immutable_masks)
                
                # Update OPC UA variables
                now = datetime.datetime.now(datetime.timezone.utc)
                await self._set_var("CrateNumMutableModules", self.nmodules, now)
                await self._set_var("ModuleIsMutable", self._module_is_mutable, now)
                
                self._poll_event.set()
                
            return f"OK: Slot {slot} Channel {channel} is now {'immutable' if immutable else 'mutable'}"
        await add_described_method("SetSlotChannelIsImmutable", set_slot_channel_is_immutable,
                                   inputs=[a("slot", ua.VariantType.Int16), a("channel", ua.VariantType.Int16), a("immutable", ua.VariantType.Boolean)])

        @uamethod
        @_report_errors
        async def set_l1_scaler_enabled(parent_node, enabled: bool):
            """Enable or disable L1 scalers on all boards."""
            logger.info(f"Setting L1 scaler enabled to {enabled}")
            async with self._lock:
                if not await self._ensure_connected(): return "ERROR: Device not connected"
                await self.system.set_l1_scalers_enabled(enabled)
                self._poll_event.set()
            return f"OK: L1 scalers {'started' if enabled else 'stopped'}"
        await add_described_method("SetL1ScalerEnabled", set_l1_scaler_enabled, inputs=[a("enabled", ua.VariantType.Boolean)])

    async def _write_fast_data(self, l2cb: L2CBStatus, monitoring: Dict[int, CTDBMonitoringData], timestamp: datetime.datetime, now: datetime.datetime):
        sc = self._get_status_code()

        await self._set_var("CrateFirmwareRevision", l2cb.firmware_version, timestamp, sc)
        await self._set_var("CrateUpTime", l2cb.uptime, timestamp, sc)
        await self._set_var("CrateMCFEnabled", l2cb.mcf_enabled, timestamp, sc)
        await self._set_var("CrateBusyGlitchFilterEnabled", l2cb.busy_glitch_filter_enabled, timestamp, sc)
        await self._set_var("CrateTIBTriggerBusyBlockEnabled", l2cb.tib_trigger_busy_block_enabled, timestamp, sc)
        await self._set_var("CrateMCFThreshold", l2cb.mcf_threshold, timestamp, sc)
        await self._set_var("CrateMCFDelay", l2cb.mcf_delay_ns, timestamp, sc)
        await self._set_var("CrateL1Deadtime", l2cb.l1_deadtime_ns, timestamp, sc)
        await self._set_var("CrateClockSourceLocal", l2cb.clock_source_local, timestamp, sc)
        await self._set_var("CrateL1ABackloopEnabled", l2cb.l1a_backloop_enabled, timestamp, sc)
        await self._set_var("CrateL1ABusySequenceEnabled", l2cb.l1a_busy_sequence_enabled, timestamp, sc)
        await self._set_var("CrateBusyTimeout", float(l2cb.busy_timeout_us), timestamp, sc)
        await self._set_var("CrateStatusRegister", l2cb.status_raw, timestamp, sc)
        await self._set_var("CrateTIBBusyStuck", l2cb.tib_busy_stuck, timestamp, sc)
        await self._set_var("CrateClockPPSAligned", l2cb.clock_pps_aligned, timestamp, sc)
        await self._set_var("CratePPSPhaseError", l2cb.pps_phase_error, timestamp, sc)
        await self._set_var("CrateClockOutputsRunning", l2cb.clock_outputs_running, timestamp, sc)
        await self._set_var("CrateTIBClockLocked", l2cb.tib_clock_locked, timestamp, sc)
        await self._set_var("CrateActiveClockSourceLocal", l2cb.active_clock_source_local, timestamp, sc)
        await self._set_var("CrateClockLockLost", l2cb.clock_lock_lost, timestamp, sc)
        await self._set_var("CrateBusyTimeoutError", l2cb.busy_timeout_error, timestamp, sc)

        # Helper to calculate difference handling 32-bit hardware rollover
        def get_diff(current, last):
            return (current - last) & 0xFFFFFFFF

        # Calculate TIB event rates using monotonic time
        now_mon = time.monotonic()
        if self._last_rate_time is not None and l2cb.uptime > 0:
            dt = now_mon - self._last_rate_time
            if dt > 0:
                # Calculate differences from last measurements (handling 32-bit rollover)
                diff_in = get_diff(l2cb.tib_input_count, self._last_tib_in)
                diff_out = get_diff(l2cb.tib_output_count, self._last_tib_out)

                # EMA with ~2s time constant: alpha = dt / (tau + dt)
                tau = 2.0
                alpha = min(1.0, dt / (tau + dt))
                
                # Input Rate: if no change, reset filter to zero immediately
                if diff_in == 0:
                    self._tib_in_rate_ema = 0.0
                else:
                    instant_in_rate = diff_in / dt
                    self._tib_in_rate_ema = alpha * instant_in_rate + (1.0 - alpha) * self._tib_in_rate_ema
                
                # Output Rate: if no change, reset filter to zero immediately
                if diff_out == 0:
                    self._tib_out_rate_ema = 0.0
                else:
                    instant_out_rate = diff_out / dt
                    self._tib_out_rate_ema = alpha * instant_out_rate + (1.0 - alpha) * self._tib_out_rate_ema

        # Update last values and rates state
        if l2cb.uptime == 0:
            # Device disconnected or reset
            self._tib_in_rate_ema = 0.0
            self._tib_out_rate_ema = 0.0
            self._last_rate_time = None
        else:
            self._last_rate_time = now_mon

        self._last_tib_in = l2cb.tib_input_count
        self._last_tib_out = l2cb.tib_output_count

        await self._set_var("CrateTIBCameraInputCount", l2cb.tib_input_count, timestamp, sc)
        await self._set_var("CrateTIBEventOutputCount", l2cb.tib_output_count, timestamp, sc)
        await self._set_var("CrateTIBCameraInputRate", self._tib_in_rate_ema, timestamp, sc)
        await self._set_var("CrateTIBEventOutputRate", self._tib_out_rate_ema, timestamp, sc)

        bc = []
        bb_en, bb_stuck = [], []
        mc, ms, mpe = [], [], []
        powered_count = 0

        for slot in self.active_slots:
            bb_en.append(bool(l2cb.busy_mask & (1 << slot)))
            bb_stuck.append(bool(l2cb.busy_stuck & (1 << slot)))
            
            m = monitoring.get(slot)
            if m:
                bc.append(m.ctdb_current_ma)
                for i in range(CHANNELS_PER_SLOT):
                    ch = i + 1
                    curr = m.channel_currents_ma[i]
                    mc.append(curr)
                    en = bool(m.power_enabled_mask & (1 << ch))
                    mpe.append(en)
                    
                    ov, un = bool(m.over_current_errors & (1 << ch)), bool(m.under_current_errors & (1 << ch))
                    if ov and un: state = "error_both"
                    elif ov: state = "error_over_current"
                    elif un: state = "error_under_current"
                    elif en: state = "on"; powered_count += 1
                    else: state = "off"
                    ms.append(state)
            else:
                bc.append(0.0)
                for _ in range(CHANNELS_PER_SLOT): mc.append(0.0); mpe.append(False); ms.append("offline")
        
        self._powered_count = powered_count
        await self._set_var("CrateNumPoweredModules", powered_count, timestamp, sc)
        await self._set_var("BoardBusyEnabled", bb_en, timestamp, sc)
        await self._set_var("BoardBusyStuckStatus", bb_stuck, timestamp, sc)
        await self._set_var("BoardBaseCurrent", bc, timestamp, sc)
        await self._set_var("ModuleCurrent", mc, timestamp, sc)
        await self._set_var("ModuleState", ms, timestamp, sc)
        await self._set_var("ModulePowerEnabled", mpe, timestamp, sc)

        # Board and Module L1 Scaler enabled status & counts are written separately
        # (see _write_l1scaler_data), since L1 scaler counts are only polled
        # intermittently rather than on every fast poll cycle.

        # Update connection timers
        mono_now = time.monotonic()
        if self._connected != self._last_connected_state:
            self._state_change_time = mono_now
            self._last_connected_state = self._connected
        
        duration_ms = round((mono_now - self._state_change_time) * 1000.0)
        uptime_ms = duration_ms if self._connected else 0.0
        downtime_ms = duration_ms if not self._connected else 0.0

        device_state = 0
        if self._connected:
            device_state = 2 if powered_count > 0 else 1

        # device_state always has Good status as the server is authoritative
        await self._set_var("device_state", device_state, now, ua.StatusCode(ua.StatusCodes.Good))
        await self._set_var("device_connected", self._connected, now, ua.StatusCode(ua.StatusCodes.Good))
        await self._set_var("device_connection_uptime", uptime_ms, now, ua.StatusCode(ua.StatusCodes.Good))
        await self._set_var("device_connection_downtime", downtime_ms, now, ua.StatusCode(ua.StatusCodes.Good))

    async def _write_l1scaler_data(self, monitoring: Dict[int, CTDBMonitoringData], l1_scalers: Dict[int, Any],
                                   timestamp: datetime.datetime, polling_enabled: bool,
                                   force_count_update: bool = False, counts_valid: bool = True):
        """Write Board/Module L1 scaler enabled status and L1 scaler counts.

        Board enabled status comes from the CTDB monitoring data (l1scaler_active).
        A module's enabled flag simply mirrors its board's enabled flag - all
        CHANNELS_PER_SLOT modules on an active board are marked enabled, all
        modules on an inactive (or offline) board are marked disabled. Count
        variables are only written when L1 scaler count polling is enabled,
        except error paths force an update to refresh timestamps/status. With
        counts_valid False (the count poll was rejected) counts are not written.
        """
        sc = self._get_status_code()

        bl1_enabled = []
        ml1_enabled = []
        num_active_boards = 0
        l1a_counts = []
        l1_counts = []

        for slot in self.active_slots:
            m = monitoring.get(slot)
            scaler = l1_scalers.get(slot)

            board_enabled = bool(m.l1scaler_active) if m else False
            bl1_enabled.append(board_enabled)
            if board_enabled:
                num_active_boards += 1
            ml1_enabled.extend([board_enabled] * CHANNELS_PER_SLOT)

            if scaler:
                l1a_counts.append(scaler.l1a_slot_count)
                l1_counts.extend(scaler.l1_channel_counts[:CHANNELS_PER_SLOT])
            else:
                l1a_counts.append(0)
                l1_counts.extend([0] * CHANNELS_PER_SLOT)

        await self._set_var("BoardL1AScalerEnabled", bl1_enabled, timestamp, sc)
        await self._set_var("ModuleL1ScalerEnabled", ml1_enabled, timestamp, sc)
        await self._set_var("CrateNumBoardL1AScalerEnabled", num_active_boards, timestamp, sc)
        await self._set_var("SystemL1ScalerPollingEnabled", polling_enabled, timestamp, sc)
        if counts_valid and (polling_enabled or force_count_update):
            await self._set_var("BoardL1AScalerCount", l1a_counts, timestamp, sc)
            await self._set_var("ModuleL1ScalerCount", l1_counts, timestamp, sc)


    async def _write_slow_data(self, configs: Dict[int, CTDBConfigData], timestamp: datetime.datetime):
        sc = self._get_status_code()
        bf, bmin, bmax = [], [], []
        te, td = [], []
        enabled_count = 0
        for slot in self.active_slots:
            c = configs.get(slot)
            if c:
                bf.append(c.firmware_version); bmin.append(c.current_limit_min_ma); bmax.append(c.current_limit_max_ma)
                for i in range(CHANNELS_PER_SLOT):
                    en = bool(c.trig_enabled_mask & (1 << (i + 1)))
                    te.append(en)
                    td.append(c.trig_delays_ns[i])
                    if en: enabled_count += 1
            else:
                bf.append(0); bmin.append(0.0); bmax.append(0.0)
                for _ in range(CHANNELS_PER_SLOT): te.append(False); td.append(0.0)
        
        self._enabled_count = enabled_count
        await self._set_var("CrateNumTriggerEnabledModules", enabled_count, timestamp, sc)
        await self._set_var("BoardFirmwareRevision", bf, timestamp, sc)
        await self._set_var("BoardCurrentLimitMin", bmin, timestamp, sc)
        await self._set_var("BoardCurrentLimitMax", bmax, timestamp, sc)
        await self._set_var("ModuleTriggerEnabled", te, timestamp, sc)
        await self._set_var("ModuleTriggerDelay", td, timestamp, sc)

    async def _do_poll_fast(self, now: datetime.datetime):
        """Perform high-frequency polling and update variables"""
        if not await self._ensure_connected():
            await self._write_fast_data(L2CBStatus.disconnected(), {}, self._last_fast_poll_time, now)
            await self._write_l1scaler_data({}, {}, self._last_fast_poll_time, False, force_count_update=True)
            await self._write_slow_data({}, self._last_slow_poll_time)
            return

        try:
            l2cb, mon = await self.system.get_fast_poll()
        except L2TCPServerError as e:
            # The server answered, so the connection is fine: keep the last
            # published values but mark them stale, rather than reporting the
            # device as disconnected. (Failing CTDB slots are omitted by the
            # server and shown as offline, not reported here.)
            logger.error(f"Fast poll rejected by server: {e}")
            self._last_contact = time.monotonic()
            await self._mark_stale(self._FAST_POLL_VARS, self._fast_poll_ok)
            await self._mark_stale(self._L1SCALER_COUNT_VARS, self._l1scaler_poll_ok)
            return
        except Exception as e:
            logger.error(f"Fast poll error: {e}")
            await self._write_connection_lost(now)
            return

        self._connected = True
        self._last_contact = time.monotonic()
        self._fast_poll_ok = self._last_contact
        self._last_fast_poll_time = now

        # Check if L1 scalers need to be polled
        any_l1scaler_active = any(m.l1scaler_active for m in mon.values())
        l1scaler_polling_enabled = any_l1scaler_active or self._l1scalers_were_active
        l1_scalers = {}
        l1_counts_valid = True
        if l1scaler_polling_enabled:
            try:
                l1_scalers = await self.system.get_l1_scalers()
                self._l1scaler_poll_ok = time.monotonic()
            except L2TCPServerError as e:
                logger.error(f"L1 scaler poll rejected by server: {e}")
                l1_counts_valid = False
            except Exception as e:
                logger.error(f"L1 scaler poll error: {e}")
                await self._write_connection_lost(now)
                return
        self._l1scalers_were_active = any_l1scaler_active

        await self._write_fast_data(l2cb, mon, self._last_fast_poll_time, now)
        await self._write_l1scaler_data(mon, l1_scalers, self._last_fast_poll_time,
                                        l1scaler_polling_enabled, counts_valid=l1_counts_valid)
        if not l1_counts_valid:
            # Keep the last counts rather than publishing zeros, but mark them stale
            await self._mark_stale(self._L1SCALER_COUNT_VARS, self._l1scaler_poll_ok)

    async def _write_connection_lost(self, now: datetime.datetime):
        """Mark the device disconnected and publish the disconnected state."""
        self._connected = False
        await self._write_fast_data(L2CBStatus.disconnected(), {}, self._last_fast_poll_time, now)
        await self._write_l1scaler_data({}, {}, self._last_fast_poll_time, False, force_count_update=True)
        await self._write_slow_data({}, self._last_slow_poll_time)

    async def _do_poll_slow(self, now: datetime.datetime):
        """Perform slow polling of configurations and update variables"""
        if not await self._ensure_connected():
            await self._write_slow_data({}, self._last_slow_poll_time)
            return

        try:
            configs = await self.system.get_slow_poll()
            self._last_slow_poll_time = now
            self._slow_poll_ok = time.monotonic()
            await self._write_slow_data(configs, self._last_slow_poll_time)
        except L2TCPServerError as e:
            # Connection is fine; keep the last published configuration but mark it stale
            logger.error(f"Slow poll rejected by server: {e}")
            await self._mark_stale(self._SLOW_POLL_VARS, self._slow_poll_ok)
        except Exception as e:
            logger.error(f"Slow poll error: {e}")
            await self._write_slow_data({}, self._last_slow_poll_time)

    async def _update_loop(self):
        logger.info("Update loop started")
        cycle = 0
        next_poll = time.monotonic()
        
        # Initialize poll timestamps
        now_utc = datetime.datetime.now(datetime.timezone.utc)
        if self._last_fast_poll_time is None:
            self._last_fast_poll_time = now_utc
        if self._last_slow_poll_time is None:
            self._last_slow_poll_time = now_utc
            
        while self._running:
            try:
                now_ts = datetime.datetime.now(datetime.timezone.utc)
                async with self._lock:
                    await self._do_poll_fast(now_ts)
                    if self._poll_event.is_set() or cycle % self.poll_ratio == 0:
                        await self._do_poll_slow(now_ts)
                        self._poll_event.clear()
            except Exception as e:
                logger.error(f"Error in update loop: {e}", exc_info=True)
            
            cycle += 1
            next_poll += self.poll_interval
            await asyncio.sleep(max(0, next_poll - time.monotonic()))

    async def _watchdog_loop(self):
        while self._running:
            await asyncio.sleep(180)
            logger.info("Status: Connected=%s, Powered=%d, Trigger=%d", self._connected, self._powered_count, self._enabled_count)

    async def _set_var(self, name: str, value: Any, timestamp: datetime.datetime, status: Optional[ua.StatusCode] = None):
        if name not in self._vars: return
        node, vtype = self._vars[name]
        try:
            dv = ua.DataValue()
            dv.Value = ua.Variant(value, vtype)
            dv.SourceTimestamp = timestamp
            if status is not None:
                dv.StatusCode = status
            
            await node.write_value(dv)
            self._last_values[name] = (value, timestamp)
        except Exception as e: logger.error(f"Update {name} failed: {e}")

    async def start(self):
        await self.init()
        async with self.server:
            self._running = True
            self._update_task = asyncio.create_task(self._update_loop())
            self._watchdog_task = asyncio.create_task(self._watchdog_loop())
            loop = asyncio.get_running_loop()
            shutdown = loop.create_future()
            for sig in (signal.SIGTERM, signal.SIGINT):
                loop.add_signal_handler(sig, shutdown.set_result, sig)
            await shutdown
            await self.stop()

    async def stop(self):
        self._running = False
        for t in [self._update_task, self._watchdog_task]:
            if t: t.cancel()
        await self.system.disconnect()

def _parse_immutable_channels(inactive_str: str) -> Set[Tuple[int, int]]:
    """Parse comma-separated list of inactive slot/channel pairs (e.g. S1C1,S18C15)"""
    import re
    inactive = set()
    if not inactive_str:
        return inactive
    parts = inactive_str.split(",")
    for part in parts:
        part = part.strip().upper()
        if not part:
            continue
        m = re.match(r"S(\d+)C(\d+)", part)
        if m:
            slot = int(m.group(1))
            chan = int(m.group(2))
            inactive.add((slot, chan))
        else:
            logger.warning(f"Invalid inactive channel format: {part}")
    return inactive

def main():
    p = argparse.ArgumentParser(
        description="L2 Trigger System OPC UA Bridge",
        formatter_class=argparse.ArgumentDefaultsHelpFormatter
    )
    p.add_argument("--device-host", default="127.0.0.1", help="Host or IP of the TCP bridge server")
    p.add_argument("--device-port", type=int, default=DEFAULT_PORT, help="Port of the TCP bridge server")
    p.add_argument("--device-timeout", type=float, default=5.0, help="TCP connection and receive timeout in seconds")
    p.add_argument("--variable-lifetime", type=float, default=10.0, help="Lifetime of variables after connection loss (seconds)")
    p.add_argument("--opcua-endpoint", default="opc.tcp://0.0.0.0:4840/l2trig/",
                   help="OPC UA server endpoint URL")
    p.add_argument("--opcua-namespace", default="http://cta-observatory.org/nectarcam/l2trig/",
                   help="OPC UA namespace URI")
    p.add_argument("--opcua-root", default="L2Trigger", metavar="PATH",
                   help="Root object path in the OPC UA address space (default: L2Trigger). Dot-separated components create nested browse levels.")
    p.add_argument("--monitoring-path", default="Monitoring",
                   help="Name of the monitoring object under the root")
    p.add_argument("--opcua-user", default=None, metavar="USER:PASS",
                   help="OPC UA username:password; if given, anonymous access is refused and only "
                        "this user is accepted (default: no authentication, anonymous access allowed)")
    p.add_argument("--poll-interval", type=float, default=1.0, help="Polling interval in seconds")
    p.add_argument("--poll-ratio", type=int, default=10, help="Ratio of fast to slow polling cycles")
    p.add_argument("--reconnection-backoff-interval", type=float, default=30.0, help="Maximum delay between reconnection attempts (seconds)")
    p.add_argument("--slots", help="Comma-separated list of slots to enable; if omitted, all slots are enabled")
    p.add_argument("--immutable-channels", default="S21C11,S21C12,S21C13,S21C14,S21C15",
                   help="Comma-separated list of inactive slot/channel pairs whose state should not be modified (e.g. S1C1,S18C15)")
    p.add_argument("--log-level", default="INFO", choices=["DEBUG", "INFO", "WARNING", "ERROR"],
                   help="Set the logging level")
    p.add_argument("--log-file", help="Optional log file path")
    args = p.parse_args()
    _configure_logging(args.log_level, args.log_file)
    
    opcua_users = {}
    if args.opcua_user:
        if ":" not in args.opcua_user:
            logger.error("Invalid --opcua-user (expected USER:PASS): %r", args.opcua_user)
            return 1
        user, _, pw = args.opcua_user.partition(":")
        opcua_users[user] = pw

    enabled_slots = None
    if args.slots:
        try:
            enabled_slots = [int(s.strip()) for s in args.slots.split(",") if s.strip()]
        except ValueError:
            logger.error(f"Invalid slots argument: {args.slots}")
            return 1
        invalid_slots = sorted(set(s for s in enabled_slots if s not in VALID_SLOTS))
        if invalid_slots:
            logger.error(f"Invalid slot(s) in --slots: {invalid_slots}; valid slots are {VALID_SLOTS}")
            return 1
        if not enabled_slots:
            logger.error("--slots must list at least one slot")
            return 1
        if len(set(enabled_slots)) != len(enabled_slots):
            logger.warning(f"Ignoring duplicate slots in --slots: {args.slots}")
        enabled_slots = sorted(set(enabled_slots))

    immutable_channels = _parse_immutable_channels(args.immutable_channels)

    # Validate inactive channels
    if enabled_slots is not None:
        active_slots_set = set(enabled_slots)
    else:
        active_slots_set = set(VALID_SLOTS)

    invalid_inactive = [(s, c) for (s, c) in immutable_channels 
                        if s not in active_slots_set or not (1 <= c <= CHANNELS_PER_SLOT)]

    if invalid_inactive:
        logger.info(f"Ignoring invalid inactive channels: {invalid_inactive}")
        immutable_channels = immutable_channels - set(invalid_inactive)
    
    server = L2TriggerBridgeServer(
        device_host=args.device_host,
        device_port=args.device_port,
        variable_lifetime=args.variable_lifetime,
        opcua_endpoint=args.opcua_endpoint,
        opcua_namespace=args.opcua_namespace,
        opcua_root=args.opcua_root,
        monitoring_path=args.monitoring_path,
        opcua_users=opcua_users,
        poll_interval=args.poll_interval,
        poll_ratio=args.poll_ratio,
        reconnection_backoff_interval=args.reconnection_backoff_interval,
        tcp_connect_timeout=args.device_timeout,
        tcp_recv_timeout=args.device_timeout,
        enabled_slots=enabled_slots,
        immutable_channels=immutable_channels
    )
    asyncio.run(server.start())

if __name__ == "__main__":
    sys.exit(main())
