define i32 @select_value(i1 %cond) {
entry:
 br i1 %cond, label %left, label %right
left:
 br label %merge
right:
 br label %merge
merge:
 %result = phi i32 [1, %left], [2, %right]
 ret i32 %result
}
