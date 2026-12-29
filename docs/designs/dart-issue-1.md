# Dart AOT のフックと値アクセスの拡張

EGM の検討案。対象は [GitHub issue #1](https://github.com/k-kozika/puredart/issues/1)。
基準コミットは `c154a71e5c38daa3807889eae0cbde90f7dbdfbf`。

## 課題と実装方針

現行のフックは Android ARM64 の関数入口で動作し、引数の変更と元関数のスキップができる。通常実行では元関数へ直接分岐するため、正常復帰後にコールバックへ戻る経路がない。`vm::Object` は基本値を読めるが、Blutter のメタデータ ABI v5 には一般フィールドやコレクションの配置が含まれない。スロットは16件固定で、コールバック実行中のスロット追跡は32ビットのマスクを使う。

issue の順に、登録数、読み取り、post hook、書き込みを進める。登録数の拡張はメタデータの更新から独立して着手できる。post hook と書き込みは、それぞれ Dart VM でスタック走査と GC 参照管理を検証してから公開する。以下の API と段階の境界はレビュー用の提案とする。

## 実装順と受け入れ条件

### 1. フック枠を拡張する

- [ ] [hook.cpp](../../dart/src/hook.cpp)、[hook_arm64.S](../../dart/src/hook_arm64.S)、[CMakeLists.txt](../../dart/CMakeLists.txt) でスロット列の定義を共有する。C++ の配列と ASM プロキシを同じ定義から生成し、既存の `hook_capacity()` から実際の上限を返す。初回の上限候補は64件とする。ビルド設定で可変にするかは、必要な範囲とバイナリサイズを確認して決める。
- [ ] `hook.cpp` のスレッドローカルな実行中管理を、スロットごとに追跡できる形へ変更する。再帰から戻った時点でも外側の実行中状態が残るようにする。重複、上限超過、インストール失敗時の片付けと `hook_count()` を検証する。解除・再利用は、呼び出し元が対象・シム・トランポリンの実行停止を保証する現在の契約で試す。コールバックからの解除は禁止とする。
- [ ] [puredart_tests.cpp](../../dart/tests/puredart_tests.cpp) で32以降のスロットと再帰を試し、[arm64_runtime_tests.cpp](../../dart/tests/arm64_runtime_tests.cpp) で17件以上、33件以上、満杯と超過、重複、解除後の再登録を確認する。[Dart README](../../dart/README.md) に上限と解除条件を反映する。

### 2. フィールドと List／Map を読めるようにする

- [ ] Blutter サブモジュールの [Metadata.h](../../dart/third_party/blutter/blutter/src/Metadata.h) と [MetadataWriter.cpp](../../dart/third_party/blutter/blutter/src/MetadataWriter.cpp) で、クラスのサイズと親 CID、フィールドの宣言元 CID・オフセット・サイズ・格納形式、対応する組み込みコレクションの CID とレイアウトを出力する。[DartClass.h](../../dart/third_party/blutter/blutter/src/DartClass.h) の既存情報を使い、継承されたフィールドの宣言元を保持する。非圧縮の数値を含め、根拠を確認できた格納形式だけを公開する。
- [ ] [meta.h](../../dart/include/puredart/meta.h) と [meta.cpp](../../dart/src/meta.cpp) で新メタデータを公開・検証する。保持された名前には宣言元を指定できる検索を用意し、名前のないフィールドは宣言元 CID とオフセットで選べるようにする。static はインスタンスフィールドの対象外とし、late は初期化子を呼ばず未初期化を返す。ABI を更新し、v5 の生成物をデータ参照前に拒否する。Blutter 側の変更が利用可能になってからサブモジュール参照と [setup-blutter.sh](../../dart/tools/blutter/setup-blutter.sh) を更新する。
- [ ] [vm.h](../../dart/include/puredart/vm.h) と [vm.cpp](../../dart/src/vm.cpp) で、継承フィールド、固定長・可変長・不変 List の長さと要素、対応する組み込み Map の列挙とキー検索を追加する。可変長 List は論理長を使い、Map は削除済みの項目を飛ばす。キー検索は VM を呼び出さず Dart と同じ比較を保証できる型だけを受け付ける。`null`、未初期化、欠損、範囲外、未対応 CID・形式を区別し、参照の寿命をコールバック内に限定する。TypedData と独自の Map は対応範囲を決めるまで未対応として返す。
- [ ] [meta_fixture.cpp](../../dart/tests/meta_fixture.cpp)、[puredart_tests.cpp](../../dart/tests/puredart_tests.cpp)、[check_metadata_filter.py](../../dart/tests/check_metadata_filter.py) と [Blutter CLI テスト](../../dart/third_party/blutter/tests/test_metadata_cli.py) で正負のケースを検証する。クラス絞り込み時にも選択クラスの継承情報を使えることと、既存のシンボル・定数検索を確認する。実 Flutter AOT では同じ値を Dart 側と C++ 側で比較し、継承、名前欠落、boxed／unboxed、late、削除済み Map 項目、入れ子を含める。ABI と再生成手順を [開発ガイド](../development.md) に記録する。

### 3. 正常復帰時の post hook を追加する

- [ ] [hook_arm64.S](../../dart/src/hook_arm64.S) と [context.h](../../dart/include/puredart/context.h) を対象に実現性を検証する。post 登録ありの場合の復帰経路が、Dart SP・CPU SP、予約レジスター、整数／FP／オブジェクトの戻り値を保持し、Dart VM のスタック走査と例外 unwind に対応できることを実 AOT 関数で確認する。CFI・BTI・ShadowCallStack の既存条件も検証する。
- [ ] 実現性を確認できた構成で [hook.h](../../dart/include/puredart/hook.h) と `hook.cpp` に post 登録を追加する。初期契約の案は、元関数が正常復帰した場合に一度だけ post が走る形とする。before がスキップを指定した場合と元関数が例外終了した場合は呼び出さない。Future を返す関数では関数自体の正常復帰を扱う。再帰、ネスト、別スレッド・isolate を呼び出し単位で分離し、例外経路でも呼び出し状態が残らないことを確認する。before の生のオブジェクト参照は持ち越さず、必要なら VM が追跡できる参照の方式を検証する。
- [ ] [arm64_runtime_targets.S](../../dart/tests/arm64_runtime_targets.S) と `arm64_runtime_tests.cpp` でレジスターと復帰値、回数と順序、再帰を確認する。実 Flutter AOT でオブジェクト参照の観測・変更、例外、その直後の正常呼び出し、元関数内で GC が発生した場合を検証する。VM スタック走査か参照ルートの成立が確認できない構成では post を有効にしない。

### 4. 値の書き込みを追加する

- [ ] `vm.h` と `vm.cpp` の書き込み API は、対応するレイアウトと型を検証できる既存の可変フィールド・List 要素・Map 値から始める。不変オブジェクト、型不一致、未対応 CID、表現できない圧縮参照は変更前に拒否する。参照代入は VM の write barrier と参照寿命を確認してから対応する。Map の挿入・削除はハッシュ表の更新と再確保を含むため別の受け入れ条件を設ける。
- [ ] Dart 側で読み返した値が一致することと、GC 実行後も参照先が有効であることを実 AOT で確認する。書き込み拒否時に内容が保たれることも確認する。

## 代替案と確認事項

- 枠数を固定して生成する方式は現行の解除・再利用契約を使える。動的なプロキシは上限の自由度を上げる一方、実行可能メモリとプロキシ寿命の管理が増える。初回は生成する枠数を増やす方式を検討する。
- 配置をランタイム側のバージョン別定数で持つと ABI の改訂を減らせる一方、対象ビルドと配置を照合しづらい。Blutter が確認できる配置をメタデータに持たせる案を検討する。選択クラスの親をどこまで出力するかと、フィールドの格納形式を何から確定するかを設計時に決める。
- 実 Flutter AOT の GC 発生と例外 unwind を観測するテスト手段、使用する Flutter/Dart ビルド、検証用アプリの置き場所は未確定。合成 ARM64 テストと実 VM テストの両方を完了条件にする。

## 検証の入口

ホストの CMake／CTest、Android ARM64 の [Dart ランタイムテスト](../development.md#android-runtime-tests)、Blutter のメタデータ生成テストを使う。実 Flutter AOT の検証は [リポジトリの Flutter アプリ](../../dart/example/app/README.md) を出発点とし、既存デモの動作を保ったまま専用の検証経路を決める。実機の4 KiB・16 KiBページ環境で実行できた構成を記録する。
