define i32 @select_value(i1 %cond) {
entry:
 br i1 %cond, label %red, label %blue
red:
 br label %merge
blue:
 br label %merge
merge:
 %result = phi i32 [2, %blue], [1, %red]
 ret i32 %result
}
