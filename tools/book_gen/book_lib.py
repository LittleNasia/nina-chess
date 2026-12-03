# -*- coding: utf-8 -*-
"""Narzedzia do budowy ksiazki startowej dla GameGeneration.

Format zgodny z Book w nina-chess/GameGeneration/book.h:
  - naglowek: 17 x uint64 (absolutne offsety bajtowe poczatku kazdego slotu ply)
  - rekordy BookPosition (112 bajtow), posortowane wg slotu
  - slot k (0-based) = ply k+1; slot 16 (ply 17) = SPECIAL_PLY, tu laduja glebokosci 17..20

Wszystko jednowatkowe: jeden proces Stockfisha (Threads=1), ewaluacje po kolei.
"""
import struct
import subprocess

import chess

SF_EXE = r"D:\chess-engines\stockfish-sf19\stockfish.exe"

NUM_SLOTS = 17        # Book::NUM_SLOTS
SPECIAL_PLY = 17      # Book::SPECIAL_PLY (ostatni slot)
HEADER_SIZE = NUM_SLOTS * 8

# BookPosition: uint64 Pieces[12] (WHITE_PAWN..WHITE_KING, BLACK_PAWN..BLACK_KING),
#               uint64 EnPassantSquare, uint32 CastlingPermissions, uint32 SideToMove
REC = struct.Struct("<12QQII")
assert REC.size == 112

HEADER = struct.Struct("<17Q")
assert HEADER.size == HEADER_SIZE

EVAL_LIMIT_CP = 100   # [-1;1] pionka = [-100;100] cp


def internal_bit(sq):
    """python-chess (a1=0, h8=63) -> indeks bitu w projekcie (h1=0, a1=7, NAME_OF_SQUARE)."""
    return 1 << (sq ^ 7)


def encode(board):
    """Pakuje pozycje do 112-bajtowego rekordu BookPosition."""
    pieces = []
    for color in (chess.WHITE, chess.BLACK):
        for pt in range(chess.PAWN, chess.KING + 1):   # Pawns, Knights, Bishops, Rooks, Queens, King
            mask = 0
            for sq in board.pieces(pt, color):
                mask |= internal_bit(sq)
            pieces.append(mask)

    ep = internal_bit(board.ep_square) if board.has_legal_en_passant() else 0

    cr = 0
    if board.has_kingside_castling_rights(chess.WHITE):
        cr |= 0b0001
    if board.has_queenside_castling_rights(chess.WHITE):
        cr |= 0b0010
    if board.has_kingside_castling_rights(chess.BLACK):
        cr |= 0b0100
    if board.has_queenside_castling_rights(chess.BLACK):
        cr |= 0b1000

    stm = 0 if board.turn == chess.WHITE else 1   # Color: WHITE=0, BLACK=1
    return REC.pack(*pieces, ep, cr, stm)


def decode(rec):
    """Odwrotnosc encode(): rekord -> chess.Board (do weryfikacji)."""
    v = REC.unpack(rec)
    board = chess.Board(None)
    for idx in range(12):
        color = chess.WHITE if idx < 6 else chess.BLACK
        pt = idx % 6 + 1
        m = v[idx]
        while m:
            low = m & -m
            sq = (low.bit_length() - 1) ^ 7
            board.set_piece_at(sq, chess.Piece(pt, color))
            m ^= low
    ep, cr, stm = v[12], v[13], v[14]
    board.turn = chess.WHITE if stm == 0 else chess.BLACK
    rights = 0
    if cr & 0b0001:
        rights |= chess.BB_H1
    if cr & 0b0010:
        rights |= chess.BB_A1
    if cr & 0b0100:
        rights |= chess.BB_H8
    if cr & 0b1000:
        rights |= chess.BB_A8
    board.castling_rights = rights
    if ep:
        board.ep_square = (ep.bit_length() - 1) ^ 7
    return board


def depth_to_slot_index(depth):
    """Glebokosc (ply) -> indeks slotu 0-based. 1..16 -> 0..15, 17..20 -> 16 (SPECIAL)."""
    return min(depth, SPECIAL_PLY) - 1


def random_walk(rng, depth):
    """Pozycja po dokladnie `depth` losowych ruchach (jednostajnie wsrod legalnych). None, jesli partia sie urwie."""
    board = chess.Board()
    for _ in range(depth):
        moves = list(board.legal_moves)
        if not moves:
            return None
        board.push(rng.choice(moves))
    return board


def is_playable(board):
    """Odrzuca pozycje mat, pat i martwe remisy (startowa pozycja partii)."""
    return not (board.is_checkmate() or board.is_stalemate() or board.is_insufficient_material())


class Stockfish:
    """Jeden proces UCI, Threads=1, ewaluacja przez `go movetime`."""

    def __init__(self, exe=SF_EXE, hash_mb=16):
        self.proc = subprocess.Popen(
            [exe], stdin=subprocess.PIPE, stdout=subprocess.PIPE, stderr=subprocess.DEVNULL,
            text=True, bufsize=1, encoding="utf-8", errors="replace")
        self.name = None
        self._send("uci")
        for line in self._until("uciok"):
            if line.startswith("id name"):
                self.name = line[len("id name "):]
        self._send("setoption name Threads value 1")
        self._send(f"setoption name Hash value {hash_mb}")
        self._send("isready")
        self._until("readyok")

    def _send(self, text):
        self.proc.stdin.write(text + "\n")
        self.proc.stdin.flush()

    def _until(self, prefix):
        lines = []
        while True:
            line = self.proc.stdout.readline()
            if not line:
                raise RuntimeError("Stockfish zakonczyl dzialanie (brak wyjscia)")
            line = line.rstrip("\r\n")
            lines.append(line)
            if line.startswith(prefix):
                return lines

    def evaluate(self, fen, movetime_ms=100):
        """Zwraca (kind, value, depth) z ostatniej pelnej iteracji; perspektywa strony na ruchu.
        kind: 'cp' | 'mate' | None (brak wyniku)."""
        self._send("ucinewgame")          # czysty TT -> kazda ewaluacja niezalezna od poprzednich
        self._send("isready")
        self._until("readyok")
        self._send("position fen " + fen)
        self._send(f"go movetime {movetime_ms}")
        lines = self._until("bestmove")
        best = None
        for line in lines:
            if not line.startswith("info") or " score " not in line:
                continue
            t = line.split()
            if "lowerbound" in t or "upperbound" in t:
                continue
            i = t.index("score")
            if i + 2 >= len(t) or t[i + 1] not in ("cp", "mate"):
                continue
            depth = int(t[t.index("depth") + 1]) if "depth" in t else None
            best = (t[i + 1], int(t[i + 2]), depth)
        return best

    def close(self):
        try:
            self._send("quit")
            self.proc.wait(timeout=10)
        except Exception:
            self.proc.kill()


def cp_white(score, board):
    """Przelicza wynik z perspektywy strony na ruchu na perspektywe bialych (cp)."""
    kind, value, _ = score
    return value if board.turn == chess.WHITE else -value


def in_range(score, board):
    """Akceptacja: cp z zakresu [-100;100] z perspektywy bialych, z pominieciem dokladnie 0 cp (=0.00)."""
    if score is None or score[0] != "cp":
        return False
    c = cp_white(score, board)
    return c != 0 and abs(c) <= EVAL_LIMIT_CP


def write_book(path, records_per_slot):
    """records_per_slot: lista 17 list bajtow-rekordow (slot 0 = ply 1 ... slot 16 = SPECIAL)."""
    offsets = []
    pos = HEADER_SIZE
    for slot in records_per_slot:
        offsets.append(pos)
        pos += len(slot) * REC.size
    with open(path, "wb") as f:
        f.write(HEADER.pack(*offsets))
        for slot in records_per_slot:
            for rec in slot:
                f.write(rec)
    return pos


def read_book_slot_counts(path):
    """Lustrzane odbicie logiki Book (book.h): liczba pozycji w kazdym slocie."""
    import os
    size = os.path.getsize(path)
    with open(path, "rb") as f:
        offsets = HEADER.unpack(f.read(HEADER_SIZE))
    counts = []
    for k in range(NUM_SLOTS):
        start = offsets[k]
        end = offsets[k + 1] if k + 1 < NUM_SLOTS else size
        counts.append((end - start) // REC.size)
    return counts
