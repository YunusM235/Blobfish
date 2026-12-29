#include "nnue.h"
#include <fstream>
#include <iostream>
#include "helperFunctions.h"

int16_t L0W[768][HIDDEN_LAYER];
int16_t L0B[HIDDEN_LAYER];
int16_t L1W[OUTPUT_BUCKETS][2*HIDDEN_LAYER];
int16_t L1B[OUTPUT_BUCKETS];

void loadNNUE(std::string filePath) {
    std::ifstream file(filePath, std::ios::binary);
    if (!file) {
        std::cerr << "Could not open NNUE file\n";
        std::exit(1);
    }
    file.read(reinterpret_cast<char*>(L0W), sizeof(L0W));
    file.read(reinterpret_cast<char*>(L0B), sizeof(L0B));
    file.read(reinterpret_cast<char*>(L1W), sizeof(L1W));
    file.read(reinterpret_cast<char*>(L1B), sizeof(L1B));
}

inline int index768(Piece piece, int square, Color sideToMove) {
    int color = (color_of(piece) == sideToMove) ? 0 : 6;
    int pieceType = type_of(piece) - 1;
    if (sideToMove==BLACK) {
        int row = square / 8;
        int column = square % 8;
        square = (7-row)*8+column;
    }
    return (color + pieceType) * 64 + square;
}

void calculateAccumulator(const Board& board, Accumulator& A) {
    for (int i = 0; i < HIDDEN_LAYER; i++) {
        A.white[i] = L0B[i];
        A.black[i] = L0B[i];
    }
    for (int i = 0; i < 64; i++) {

        Piece piece = board.getPieceOnSquare(i);
        if (piece == EMPTY) continue;

        int wFeature = index768(piece, i, WHITE);
        int bFeature = index768(piece, i, BLACK);

        for (int j = 0; j < HIDDEN_LAYER; j++) {
            A.white[j] += L0W[wFeature][j];
            A.black[j] += L0W[bFeature][j];
        }
    }
}

// takes in accumulator for one side and the weights.
// applies SCReLU to accumulator values and multiplies with the weight and then sums everything
int64_t screlu_weight(const int16_t* acc, const int16_t* weights) {
    int32_t sum = 0;
    for (int i=0; i<HIDDEN_LAYER; i++) {
        int x;
        if (acc[i]<0) x = 0;
        else if (acc[i]>QA) x = QA;
        else x = acc[i];
        int16_t y = x * weights[i];
        sum += y * x;
    }
    return sum;
}

int evaluateNNUE(const Accumulator& A, const Board& board) {

    int pieces = countSetBits(board.getOccupiedBitboard());
    int bucket = (pieces - 2) / 4;

    Color sideToMove = board.getSideToMove();

    const int16_t* movingA = (sideToMove == WHITE) ? A.white : A.black;
    const int16_t* otherA = (sideToMove == WHITE) ? A.black : A.white;
    int64_t sum = 0;
    sum += screlu_weight(movingA, L1W[bucket]);
    sum += screlu_weight(otherA, L1W[bucket] + HIDDEN_LAYER);
    sum += static_cast<int64_t>(QA) * L1B[bucket];
    return static_cast<int>((sum * SCALE / (static_cast<int64_t>(QA) * QA * QB)));
}

inline void addFeature(Accumulator& acc, Piece piece, int square) {
    int w = index768(piece, square, WHITE);
    int b = index768(piece, square, BLACK);
    for (int i = 0; i < HIDDEN_LAYER; i++) {
        acc.white[i] += L0W[w][i];
        acc.black[i] += L0W[b][i];
    }
}

inline void removeFeature(Accumulator& acc, Piece piece, int square) {
    int w = index768(piece, square, WHITE);
    int b = index768(piece, square, BLACK);
        for (int i = 0; i < HIDDEN_LAYER; i++) {
        acc.white[i] -= L0W[w][i];
        acc.black[i] -= L0W[b][i];
    }
}

void AccumulatorStack::addMove(const Board& board, Move move) {
    index++;

    Accumulator& newAcc = stack[index];
    const Accumulator& oldAcc = stack[index-1];
    
    int source = move.sourceSquare();
    int target = move.targetSquare();
    Piece movingPiece = board.getPieceOnSquare(source);
    Color side = color_of(movingPiece);
    Color otherSide = side==WHITE?BLACK:WHITE;

    if (move.moveType() == NORMAL) {
            Piece capturedPiece = board.getPieceOnSquare(target);
            int wSource = index768(movingPiece, source, WHITE);
            int wTarget = index768(movingPiece, target, WHITE);
            int bSource = index768(movingPiece, source, BLACK);
            int bTarget = index768(movingPiece, target, BLACK);
            if (capturedPiece == EMPTY) {
                for (int i=0; i<HIDDEN_LAYER; i++) {
                    newAcc.white[i] = oldAcc.white[i] - L0W[wSource][i] + L0W[wTarget][i];
                    newAcc.black[i] = oldAcc.black[i] - L0W[bSource][i] + L0W[bTarget][i];
                }
            } else {
                int wCaptured = index768(capturedPiece, target, WHITE);
                int bCaptured = index768(capturedPiece, target, BLACK);
                for (int i=0; i<HIDDEN_LAYER; i++) {
                    newAcc.white[i] = oldAcc.white[i] - L0W[wSource][i] + L0W[wTarget][i] - L0W[wCaptured][i];
                    newAcc.black[i] = oldAcc.black[i] - L0W[bSource][i] + L0W[bTarget][i] - L0W[bCaptured][i];
                }
            }

            
            return;
    }

    newAcc = oldAcc; 

    if (move.moveType() == CASTLE) {
        removeFeature(newAcc, movingPiece, source);
        addFeature(newAcc, movingPiece, target);
        Piece rook = get_piece(side, ROOK);
        int rookSource, rookTarget;
        switch (target) {
            case G1: 
                rookSource = H1; 
                rookTarget = F1; 
                break;
            case C1: 
                rookSource = A1; 
                rookTarget = D1; 
                break;
            case G8: 
                rookSource = H8; 
                rookTarget = F8; 
                break;
            case C8:  
                rookSource = A8; 
                rookTarget = D8; 
                break;
            default: break;
        }
        removeFeature(newAcc, rook, rookSource);
        addFeature(newAcc, rook, rookTarget);
        return;
    }

    if (move.moveType() == PROMOTION) {
        Piece capturedPiece = board.getPieceOnSquare(target);
        Piece promotedPiece = get_piece(side, static_cast<PieceType>(move.pawnPromotion() + 2));
        removeFeature(newAcc, movingPiece, source);
        if (capturedPiece != EMPTY) removeFeature(newAcc, capturedPiece, target);
        addFeature(newAcc, promotedPiece, target);
        return;
    }

    if (move.moveType() == EN_PASSANT) {
        int square = (side == WHITE) ? target + SOUTH : target + NORTH;
        removeFeature(newAcc, movingPiece, source);
        removeFeature(newAcc, get_piece(otherSide, PAWN), square);
        addFeature(newAcc, movingPiece, target);
        return;
    }
}
