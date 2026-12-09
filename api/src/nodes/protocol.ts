// TypeScript view of proto/openstreamer/v1/{stream,node}.proto as produced by @grpc/proto-loader
// with { keepCase: false, longs: Number, enums: String, defaults: true, oneofs: true }.
// test/protocol.test.ts round-trips these shapes through the real .proto files to catch drift.
import path from 'node:path';
import { fileURLToPath } from 'node:url';

export const PROTO_DIR = path.resolve(path.dirname(fileURLToPath(import.meta.url)), '../../../proto');
export const NODE_PROTO = 'openstreamer/v1/node.proto';

export const PROTO_LOADER_OPTIONS = {
  keepCase: false,
  longs: Number,
  enums: String,
  defaults: true,
  oneofs: true,
  includeDirs: [PROTO_DIR],
};

export type ProtoStreamState =
  | 'STREAM_STATE_UNSPECIFIED'
  | 'STREAM_STATE_STARTING'
  | 'STREAM_STATE_WAITING_PEER'
  | 'STREAM_STATE_STREAMING'
  | 'STREAM_STATE_STOPPING'
  | 'STREAM_STATE_STOPPED'
  | 'STREAM_STATE_FAILED'
  | 'STREAM_STATE_RESTARTING';

export type ProtoLogLevel = 'LOG_LEVEL_UNSPECIFIED' | 'LOG_LEVEL_DEBUG' | 'LOG_LEVEL_INFO' | 'LOG_LEVEL_WARNING' | 'LOG_LEVEL_ERROR';

export interface ProtoStreamConfig {
  streamId: string;
  name: string;
  input: {
    kind: 'KIND_FILE' | 'KIND_URL';
    path: string;
    mediaScope: string;
    url: string;
    realtime: boolean;
    loop: boolean;
  };
  output: {
    protocol: 'PROTOCOL_SRT' | 'PROTOCOL_RTMP';
    url: string;
    srt?: {
      mode: 'MODE_UNSPECIFIED' | 'MODE_CALLER' | 'MODE_LISTENER' | 'MODE_RENDEZVOUS';
      passphrase: string;
      pbkeylen: number;
      streamid: string;
      latencyMs: number;
    };
  };
}

export interface ProtoStreamStats {
  packetsOut: number;
  bytesOut: number;
  bitrateKbps: number;
  videoFps: number;
  mediaTimeMs: number;
  uptimeMs: number;
  reconnects: number;
}

export interface NodeStreamStatus {
  streamId: string;
  state: ProtoStreamState;
  message: string;
  restarts: number;
  pid: number;
}

export interface NodeRegister {
  nodeId: string;
  hostname: string;
  version: string;
  cpuCores: number;
  memoryTotalBytes: number;
  maxStreams: number;
  mediaRoot: string;
  listenPortMin: number;
  listenPortMax: number;
  running: NodeStreamStatus[];
  /** Random per manager process; '' from managers that predate it. */
  instanceId: string;
}

export interface NodeHeartbeat {
  seq: number;
  cpuPercent: number;
  memoryUsedBytes: number;
  memoryTotalBytes: number;
  streamCount: number;
}

export interface NodeEvent {
  event?: 'register' | 'heartbeat' | 'status' | 'stats' | 'log';
  register?: NodeRegister | null;
  heartbeat?: NodeHeartbeat | null;
  status?: NodeStreamStatus | null;
  stats?: { streamId: string; stats: ProtoStreamStats | null } | null;
  log?: { streamId: string; level: ProtoLogLevel; message: string; unixMs: number } | null;
}

export type NodeCommand =
  | { start: { config: ProtoStreamConfig } }
  | { stop: { streamId: string; reason: string } }
  | { reconcile: { desired: ProtoStreamConfig[] } };
