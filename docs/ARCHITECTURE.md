# Architecture

MiniKV is a single-node LSM-tree engine. This document shows the three main data paths; the class layout is intentionally small (see [`CODE_TOUR.md`](CODE_TOUR.md) for the file order).

## Write and recovery path

```mermaid
flowchart LR
    W[Put / Delete / WriteBatch]
    Q[Writer queue / group commit]
    WAL[CRC WAL]
    MEM[Mutable MemTable]
    IMM[Immutable MemTable]
    FLUSH[Background Flush]
    SST[SSTableBuilder]
    VS[VersionSet / Manifest]
    CLEAN[Obsolete/orphan cleanup]

    W --> Q
    Q --> WAL
    WAL --> MEM
    MEM -->|size threshold| IMM
    IMM --> FLUSH
    FLUSH --> SST
    SST --> VS
    VS --> CLEAN
```

The durability order is: WAL durability, MemTable visibility, durable SSTable creation, authoritative Manifest/Version installation, then obsolete-file deletion.

## Point-read path

```mermaid
flowchart LR
    G[Get snapshot sequence]
    M[Mutable + immutable MemTables]
    V[VersionSet candidates]
    L0[L0 overlapping files]
    LN[L1+ range candidate]
    TC[Bounded TableCache]
    BF[Bloom filter]
    IDX[SSTable index/data block]
    BC[Sharded BlockCache]
    OUT[Visible value / tombstone]

    G --> M
    M -->|miss| V
    V --> L0
    V --> LN
    L0 --> TC
    LN --> TC
    TC --> BF
    BF -->|possible hit| IDX
    IDX <--> BC
    IDX --> OUT
```

L0 may overlap and therefore requires multiple candidates. L1+ is maintained as non-overlapping key ranges, enabling range selection rather than all-table scanning.

## Compaction path

```mermaid
flowchart LR
    V[VersionSet]
    P[CompactionPicker]
    IN[Overlapping input SSTables]
    MERGE[Streaming version-aware merge]
    B[SSTableBuilder]
    SPLIT[Split output files]
    INSTALL[Manifest / Version install]
    DELETE[Obsolete-file cleanup]

    V --> P
    P --> IN
    IN --> MERGE
    MERGE --> B
    B --> SPLIT
    SPLIT --> INSTALL
    INSTALL --> DELETE
```

Streaming output avoids materializing the complete compaction result in memory. The implementation intentionally does not include subcompaction or distributed replication.
