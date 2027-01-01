# Hermes の stripped ELF 解析と React Native のフック拡張

EGM の検討案。対象は [GitHub issue #2](https://github.com/k-kozika/puredart/issues/2)。
基準コミットは `c154a71e5c38daa3807889eae0cbde90f7dbdfbf`。

## 課題と実装方針

現行の `profile.py` は、シンボル、DWARF、Ret の命令列、HBC 版ごとの一部固定値から `RuntimeProfile` を出力する。実行時は ELF Build ID・HBC 版・入口命令・Ret のディスパッチ先を照合する。`install(module, profile)` は Number の戻り値フックだけを登録した場合も、文字列登録関連を含む全5箇所の入口を検証する。そのため Ret の検出成功と、現在の `install` に渡せるプロファイルの生成成功はそれぞれ判定する。

最初に stripped ELF と対応する HBC から現行機能に必要なプロファイルを得る。次に通常のインタープリター関数の引数・before・skip を追加する。オブジェクトのプロパティ操作と、React Native の React Hooks が管理する状態の書き換えも対象にする。RN の数値状態は before の引数変更が通った段階で検証できる。未確定の ABI とレイアウトは対応版ごとの検証結果で判断する。

## 実装順と受け入れ条件

### 1. stripped ELF からプロファイルを作る

- [ ] [profile.py](../../hermes/tools/profile.py) の既存抽出を比較用に残し、stripped 解析の入口を追加する。[tools/android.py](../../tools/android.py) の APK 抽出と既存 HBC リーダーを使い、解析に渡る ELF と HBC を明確にする。ARM64、HBC 96〜99、Build ID の有無、必要な ELF 領域を検査し、APK・ELF・HBC の入力は読み取り専用で扱う。
- [ ] [hooktools/elf.py](../../tools/hooktools/elf.py) の ELF・再配置処理を再利用し、必要な場合に限り対応形式を追加する。[formats.lock.json](../../hermes/src/formats.lock.json) の Ret 定義と読み取った HBC を使って、ディスパッチ表、Ret の入口、IP・フレーム・戻り値オペランドの候補を評価する。一意に特定できた項目、競合候補、未検出理由を記録する。この段階の出力は解析レポートとする。
- [ ] `profile.py` に CodeBlock 生成、RuntimeModule 破棄、文字列登録に関わる入口と、callee の位置、CodeBlock の位置、旧 VM のポインター復号情報、`factory_sret` 等の ABI を検証する段階を追加する。HBC 版で処理の候補を絞り、ビルド固有の値は解析対象から根拠を得る。[profile_fields.py](../../hermes/tools/profile_fields.py) の順序で、必須項目をすべて確定できた場合に限って既存形式の JSON と C++ ヘッダーを出力する。失敗時は診断と非ゼロ終了を返し、今回の生成に成功したように見える出力を残さない。
- [ ] [runtime.cpp](../../hermes/src/runtime.cpp) の `install(module, profile)` に生成したプロファイルを渡す。Build ID と HBC の一致、入口の命令、Ret のディスパッチ先の照合を通す。誤った Build ID・命令・ディスパッチ先で、フックが有効化されず既存状態を変更しないことをテストする。同梱プロファイルへ登録せずにテスト用 VM で既存の Number 戻り値フックと文字列置換が通ることを確認する。
- [ ] [device_suite.py](../../hermes/tools/device_suite.py) と [device.cpp](../../hermes/tests/device.cpp) を使い、strip 前の同一ビルドから取得した正解値と照合する。固定値に依存する正解項目は VM ソースまたは逆アセンブリと実 VM の結果でも確認する。検出器の入力と比較データを分離し、HBC 96〜99、複数の最適化・リンク設定、検出器の調整に使わないビルドを含める。誤候補、欠損、未対応再配置の負例をホストテストに追加し、[Hermes README](../../hermes/README.md) に対応範囲を記録する。

### 2. 引数、before、skip を追加する

- [ ] [purehermes.h](../../hermes/include/purehermes/purehermes.h) に before コールバックとコンテキストの API を設計する。引数数、各引数、`this` を参照できるようにし、引数の初期変更対象は Number、bool、null、undefined とする。範囲外・未対応の値表現の結果を定義する。状態はコールバック中の呼び出しにひも付ける。
- [ ] `runtime.cpp` と [dispatch_arm64.S](../../hermes/src/dispatch_arm64.S) の変更に先立ち、JS→JS と JSI からの呼び出しで VM フレームと引数が利用可能になる地点を確認する。双方で関数本体が引数を読む前に一度だけ before が動くことを検証する。共有バイトコードを持つ関数は既存の CodeBlock に基づく照合を使い、同一関数と誤認しないことを確認する。追加で必要な位置情報や ABI はプロファイル解析と実行時照合にも反映する。
- [ ] skip は通常関数の呼び出し元に指定値で復帰する経路から実装する。元関数の副作用が生じず、VM フレームと IP が復元されることを検証する。初期契約の案では、通常の実行は before → 元関数 → 正常な Number 戻り値の `on_return` とし、skip と例外終了では既存 `on_return` を呼ばない。constructor、generator・async の再開、JIT・native 関数は対応判定と契約を個別に決める。
- [ ] [fixture.js](../../hermes/tests/fixture.js) と `device.cpp` で、JS→JS／JSI、再帰、複数 Runtime、引数なし、`this`、共有バイトコード、例外直後の呼び出し、skip 時の副作用とコールバック順を検証する。既存の `on_return` と文字列置換の回帰テストも実行する。

### 3. プロパティの操作を追加する

- [ ] `purehermes.h` と `runtime.cpp` で、通常オブジェクトの既存 own data property をコールバック内で読む API を設計する。値が `undefined` の場合、プロパティの欠損、未対応のオブジェクトを区別する。getter／setter、prototype、Proxy、配列 index は JS の再実行・例外・GC の条件を整理してから扱う。
- [ ] 変更と追加は、VM の handle、write barrier、プロパティ属性を確認してから段階的に実装する。読み取りと値の変更を JS 側で照合し、GC が動いた後も参照が有効であることを確認する。アプリ自身のプロパティアクセスの監視・変更を扱う場合は、アクセス命令とインラインキャッシュ経路を含む別の検証項目を設ける。

### 4. React Native の React Hooks の状態を書き換える

- [ ] [RN のカウンター](../../hermes/example/app/src/app/index.tsx) と [デモのネイティブ側](../../hermes/example/demo/demo.cpp) を検証に使う。既存デモは `setCounter(counterStep)` の updater が返す Number を変更する。新しい検証では、名前付きの JS 関数から `useState` の setter に直接値を渡す経路も用意し、before でその引数を変更する。対象関数はリリース HBC の既存セレクターで指定し、React の setter が変更後の値を通常の更新キューへ入れることを確認する。[React の useState](https://react.dev/reference/react/useState)
- [ ] RN のリリース APK で、数値の直接更新と関数型 updater の両方について、React が次の描画に変更後の値を反映することを確認する。別の Hook と、同じコンポーネントを使う対象外インスタンスも同時に描画し、それぞれの期待値と照合する。初回マウント、連続更新、再マウント、通常の更新経路も試す。インスタンスの区別が必要な検証では、対象の呼び出し経路をテストアプリで明示する。
- [ ] 次の段階で、`useReducer` の dispatch に渡す action と reducer が返す次の状態を扱う範囲を決める。オブジェクト値を渡す場合は値の寿命を検証し、React が変更を認識できる新しい値で更新する。複合値の実装は段階3で使う handle と GC の検証に依存する。対応する RN／React の組み合わせと検証結果を [デモ README](../../hermes/example/demo/README.md) に記録する。[React の useReducer](https://react.dev/reference/react/useReducer)

## 代替案と確認事項

- 現行の `RuntimeProfile` を一括生成すれば、既存の `install` と同じ契約を維持できる。Number フック向けにプロファイルの必須項目を減らす案では初回に抽出する項目が少なくなるが、インストール時の機能依存と部分プロファイルの契約変更を伴う。全項目の検出が困難な場合に、後者を独立した設計判断として扱う。
- エントリー候補を単一の逆アセンブリパターンだけで採用すると、最適化やリンク条件の差を区別しづらい。再配置、参照関係、データフローのうち何を必須の根拠にするかを項目ごとに定義する。汎用解析器を作るかは、対応を約束するビルド範囲と候補の誤検出結果を見て判断する。
- before の共通入口で JS→JS と JSI の両方を捕捉できるか、各版で検証対象とする再配置・最適化設定、調整に使わないビルドの選定は未確定。識別できない版は検出レポートに理由を記録する。
- RN の最初の対象は、関数セレクターで特定できる `useState` の更新経路とする。React 内部の Hook セルに直接アクセスする案では、React の版ごとの配置と、更新を描画へ反映する方法を確かめる必要がある。コンポーネント名や Hook の順番による汎用の指定方式が必要かは、先に検証アプリで対象識別の要件を確認して決める。

## 検証の入口

既存のホスト CTest と `tools/tests` に加え、[Hermes Android テスト手順](../../hermes/README.md#reproduce-the-android-suite) の `build_toolchains.py` → `device_suite.py` → `run_device.py` を使う。HBC 96〜99 の各結果に、VM の Build ID、解析入力の構成、実機ページサイズ、回帰テストの結果を残す。実行時のテストはリポジトリの検証用 APK で再現する。
