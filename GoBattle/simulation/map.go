// マップデータの読込と構文解析を担当するファイル。

package simulation

import (
	"encoding/binary"
	"fmt"
	"math"
	"os"
	"strconv"
)

// PlayerSpawnObject はプレイヤー出現地点を示す MapObject.Type の値。
const PlayerSpawnObject = 4

// MapObject はマップファイル内の1オブジェクト。
type MapObject struct {
	Name            string // オブジェクト名。
	Type            byte   // 形状（0=Box、1=Sphere、2=Cylinder、3=Cone、4=PlayerSpawn、5=Model）。
	Position        Vec3   // 位置。
	RotationDegrees Vec3   // 回転（度、pitch・yaw・roll）。
	Scale           Vec3   // 拡大率。
	Color           Vec3   // 表示色（RGB）。
	Ground          bool   // 床として扱うなら true。
	ModelPath       string // Model 形状のモデルファイルパス。
	Collision       bool   // 衝突判定を持つなら true。
	CollisionCenter Vec3   // 衝突箱の中心オフセット（拡大前のローカル座標）。
	CollisionHalf   Vec3   // 衝突箱の半分の大きさ（拡大前のローカル座標）。
}

// MapData は読み込んだマップ全体。
type MapData struct {
	Name    string      // マップ名。
	Objects []MapObject // マップ内のオブジェクト一覧（ファイルの記述順）。
}

// std::quoted と同じく、引用符の中の逆斜線は次の一文字を引用する。
// JSON の \n 等へ変換するとマップ名やモデルパスの hash が変わる。
func mapTokens(data []byte) ([]string, error) {
	var tokens []string
	for position := 0; position < len(data); {
		if data[position] <= ' ' {
			position++
			continue
		}
		var token []byte
		if data[position] == '"' {
			position++
			closed := false
			for position < len(data) {
				value := data[position]
				position++
				if value == '"' {
					closed = true
					break
				}
				if value == '\\' {
					// 引用する次の文字が欠けている。途中のパスを完成した値として返さない。
					if position == len(data) {
						return nil, fmt.Errorf("unfinished quoted map token")
					}
					value = data[position]
					position++
				}
				token = append(token, value)
			}
			// 閉じ引用符のないデータは、以降の項目の境界も確定できないため全体を拒否する。
			if !closed {
				return nil, fmt.Errorf("unfinished quoted map token")
			}
		} else {
			start := position
			for position < len(data) {
				if data[position] <= ' ' {
					break
				}
				position++
			}
			token = append(token, data[start:position]...)
		}
		tokens = append(tokens, string(token))
	}
	return tokens, nil
}

// mapReader はマップ原文のトークン列を先頭から読む。
type mapReader struct {
	tokens   []string // 字句解析済みのトークン列。
	position int      // 次に読むトークンの位置。
	err      error    // 最初に起きた読み取りエラー。
}

// next は読取り位置を進め、欠落は err に残す。呼出し側が検査するまで空文字で処理を続ける。
func (reader *mapReader) next() string {
	if reader.position >= len(reader.tokens) {
		reader.err = fmt.Errorf("map ended at token %d", reader.position)
		return ""
	}
	value := reader.tokens[reader.position]
	reader.position++
	return value
}

// number は C++ と同じ float32 精度で読む。数値の読取り失敗はマップ全体の失敗へ伝える。
func (reader *mapReader) number() float32 {
	value, err := strconv.ParseFloat(reader.next(), 32)
	if err != nil {
		reader.err = fmt.Errorf("invalid map number at token %d: %w", reader.position, err)
	}
	return float32(value)
}

// vector は数値を3つ読んで Vec3 にする。
func (reader *mapReader) vector() Vec3 {
	return Vec3{reader.number(), reader.number(), reader.number()}
}

// flag は保存形式の 0/1 だけを受け付ける。他の文字列を false として正常扱いしない。
func (reader *mapReader) flag() bool {
	value := reader.next()
	if value == "0" {
		return false // "0" は false として正しい値。
	}
	if value == "1" {
		return true
	}
	reader.err = fmt.Errorf("invalid map flag at token %d", reader.position)
	return false // 0/1 以外の値。エラーを記録して false を返す。
}

// LoadMap は指定ファイルを読む。失敗時に別マップへ置換せず、起動側へ理由を返す。
func LoadMap(path string) (MapData, error) {
	data, err := os.ReadFile(path)
	if err != nil {
		return MapData{}, err
	}
	return ParseMap(data)
}

// ParseMap は HKMAP 1〜5 の版ごとの項目を読み、検証済みのマップだけを返す。
func ParseMap(data []byte) (MapData, error) {
	tokens, err := mapTokens(data)
	if err != nil {
		return MapData{}, err
	}
	reader := mapReader{tokens: tokens}
	// 別ファイルをマップとして解釈しないため、内容を読む前に形式を識別する。
	if reader.next() != "HKMAP" {
		return MapData{}, fmt.Errorf("missing HKMAP signature")
	}
	version, err := strconv.Atoi(reader.next())
	if err != nil {
		return MapData{}, err
	}
	// 対応外の版は項目の並びが保証されないので、推測して読み進めない。
	if version < 1 {
		return MapData{}, fmt.Errorf("unsupported map version %d", version)
	}
	if version > 5 {
		return MapData{}, fmt.Errorf("unsupported map version %d", version)
	}
	if reader.next() != "map_name" {
		return MapData{}, fmt.Errorf("missing map_name")
	}
	result := MapData{Name: reader.next()}
	if result.Name == "" {
		return MapData{}, fmt.Errorf("empty map name")
	}
	if version >= 4 {
		if reader.next() != "lighting" {
			return MapData{}, fmt.Errorf("missing lighting")
		}
		// 照明はクライアントが描画する。hash と戦闘計算の対象外だが形式は検査する。
		for index := 0; index < 13; index++ {
			reader.number()
		}
		if _, err := strconv.Atoi(reader.next()); err != nil {
			return MapData{}, err
		}
	}
	kinds := map[string]byte{"Box": 0, "Sphere": 1, "Cylinder": 2, "Cone": 3, "PlayerSpawn": 4, "Model": 5}
	for reader.position < len(tokens) {
		if reader.next() != "object" {
			return MapData{}, fmt.Errorf("expected object at token %d", reader.position)
		}
		object := MapObject{Name: reader.next(), Ground: true, Collision: true, CollisionHalf: Vec3{.5, .5, .5}}
		kind, found := kinds[reader.next()]
		// 未知の形状を Box などに読み替えると、クライアントと遮蔽結果が食い違う。
		if !found {
			return MapData{}, fmt.Errorf("unknown map object type")
		}
		object.Type = kind
		object.Position = reader.vector()
		object.RotationDegrees = reader.vector()
		object.Scale = reader.vector()
		object.Color = reader.vector()
		// 古い版で省略される項目には上で用意した既定値を使い、新しい版だけ追加項目を読む。
		if version >= 2 {
			object.Ground = reader.flag()
		}
		if version >= 3 {
			object.ModelPath = reader.next()
		}
		if version >= 5 {
			object.Collision = reader.flag()
			object.CollisionCenter = reader.vector()
			object.CollisionHalf = reader.vector()
		}
		// 途中まで組み立てた物体は登録しない。欠落や不正数値を含むマップ全体を失敗にする。
		if reader.err != nil {
			return MapData{}, reader.err
		}
		if object.Name == "" {
			return MapData{}, fmt.Errorf("empty object name")
		}
		if object.Type == 5 {
			if object.ModelPath == "" {
				return MapData{}, fmt.Errorf("model path missing")
			}
		}
		for _, vector := range []Vec3{object.Position, object.RotationDegrees, object.Scale, object.Color, object.CollisionCenter, object.CollisionHalf} {
			// NaN・無限大を格子座標や衝突計算へ渡すと比較が壊れる。
			if !validVector(vector) {
				return MapData{}, fmt.Errorf("non-finite map object %s", object.Name)
			}
		}
		for axis := 0; axis < 3; axis++ {
			// 反転・退化した形状はこの形式では受け付けず、正の寸法だけで衝突を構築する。
			if object.Scale[axis] <= 0 {
				return MapData{}, fmt.Errorf("invalid object scale")
			}
			if object.CollisionHalf[axis] <= 0 {
				return MapData{}, fmt.Errorf("invalid collision extent")
			}
		}
		result.Objects = append(result.Objects, object)
	}
	if reader.err != nil {
		return MapData{}, reader.err
	}
	return result, nil
}

// Fingerprint はマップと体寸法の一致確認用 FNV-1a 値を作る。認証用のハッシュではない。
// C++ と同じ項目順・バイト列を使う。通信ヘッダーと異なり、ここでの整数表現は little endian。
func (world MapData) Fingerprint(body PlayerBody) uint64 {
	hash := uint64(14695981039346656037)
	addBytes := func(data []byte) {
		for _, value := range data {
			hash ^= uint64(value)
			hash *= 1099511628211
		}
	}
	addInteger := func(value uint32) { addBytes(binary.LittleEndian.AppendUint32(nil, value)) }
	addString := func(value string) { addInteger(uint32(len(value))); addBytes([]byte(value)) }
	addFloat := func(value float32) {
		// 数値として同じ +0/-0 を同じビット列にし、不要な不一致を防ぐ。
		if value == 0 {
			value = 0
		}
		addInteger(math.Float32bits(value))
	}
	addFlag := func(value bool) {
		if value {
			addBytes([]byte{1})
			return
		}
		addBytes([]byte{0})
	}
	addString(world.Name)
	addFloat(body.Radius)
	addFloat(body.HalfHeight)
	addInteger(uint32(len(world.Objects)))
	for _, object := range world.Objects {
		addString(object.Name)
		addBytes([]byte{object.Type})
		for _, vector := range []Vec3{object.Position, object.RotationDegrees, object.Scale, object.Color} {
			for _, value := range vector {
				addFloat(value)
			}
		}
		addFlag(object.Ground)
		addFlag(object.Collision)
		for _, vector := range []Vec3{object.CollisionCenter, object.CollisionHalf} {
			for _, value := range vector {
				addFloat(value)
			}
		}
		addString(object.ModelPath)
	}
	// 0 は未設定を表すため、計算結果としては使わない。
	if hash == 0 {
		return 1
	}
	return hash
}
