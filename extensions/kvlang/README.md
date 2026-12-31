# kvlang for Visual Studio Code

Open a `.kv` file to highlight [kvlang](https://github.com/array2d/kvlang) source. The extension works offline and requires no compiler or runtime.

```kv
lib math/ {
    def twice(*int64 #value) -> (*int64 #result) {
        *result = *value × 2
    }
}

def test() -> () {
    answer:int64 = math/twice(21)
    println(answer)
}
```

## What gets highlighted

- Functions such as `math/twice` and read/write kernels such as `stdout/_write` have distinct TextMate scopes.
- Structures and maps share a value group scope. Library names, typed paths and parameter names such as `#value` have their own scopes.
- Types include integers, floating-point formats such as `float4/e2m1`, bit widths and arrays.
- Editing support includes bracket matching, automatic closing pairs, indentation and nested block comments.

## Using the extension

Install **kvlang-vscode** by **Array2D** from the Extensions view or run this command.

```sh
code --install-extension array2d.kvlang-vscode
```

If another extension opens your `.kv` files, click the language name in the status bar and select **kvlang**. Kivy also uses `.kv`, so if you work with both languages, add this entry only to the kvlang project's workspace settings. To use kvlang for every `.kv` file in the current profile, add it to your user settings.

```json
{
    "files.associations": { "*.kv": "kvlang" }
}
```

Light and dark themes use the colors from the [official Python tutorial](https://docs.python.org/3/tutorial/controlflow.html#defining-functions). Function definitions stand out. Calls, variables and parameters share the same text color. Read/write kernels stay green, and structures and maps share the kvlang group color.

[Tutorials](https://github.com/array2d/kvlang/tree/master/tutorial) · [Report a highlighting issue](https://github.com/array2d/kvlang/issues) · [MIT license](https://github.com/array2d/kvlang/blob/master/LICENSE)
